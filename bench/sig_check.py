#!/usr/bin/env python3
"""bench/sig_check.py — static structural checks on a patch's normalized signal form.

WHY THIS EXISTS
---------------
PF-079 (docs/BUGS.md): over 325 compiled cells, render-safety ran 25-40pp BELOW
compile rate.  Both root-caused mechanisms compile and type-check cleanly, so
`faust -lang cpp` -- the only gate `llm/generate.py` has -- cannot see either:

  1. *Unbounded upward gain at the silence limit.*  `ba.linear2db` is
     `20*log10(max(ma.MIN, g))` (/usr/share/faust/basics.lib:163) and `ma.MIN`
     is 1.175494351e-38 (maths.lib:276), so an unfloored envelope bottoms out at
     -758.6 dB and a makeup-gain formula inverts that to +728.6 dB.
  2. *`select2` arm-order inversion.*  `ba.if(c,then,else) = select2(c,else,then)`
     (basics.lib), so the naive reading of `select2` is backwards; a limiter
     written the obvious way replaces every SUB-threshold sample with the
     threshold constant.  Both arm orders have identical arity, which is why the
     compiler is silent.

`bench/render_oracle.py` catches both -- but only at DEFAULT parameter values,
because that is what it renders at (R3 §6: "A patch whose cutoff knob does
nothing scores identically to one that works").  **The claim this module makes
over the render oracle is parameter independence**: it reads the program, not one
render of it, so it still fires on a patch that is only defective at
`threshold=-60`.  That is a strictly larger catch set, for ~70ms and no audio.

WHAT IT IS NOT
--------------
Not a gate on generation, and it must not become one.  `FaustEngine.cpp:377-386`
already rules on this exact gap, about this exact class of defect:

    "No static check on the compiled DSP alone can tell those apart; it needs the
     PROMPT's intended topology captured as a separate acceptance assertion ...
     Do not try to close that gap here."

Two gates that can disagree is this project's named recurring defect, so this
lives in bench/ and reports.  `select2_clamp_direction` in particular emits a
FACT, never a verdict: a noise gate legitimately wants a floor and a limiter
wants a ceiling, and nothing in the signal graph knows which was asked for.

WHY `-norm1` AND NOT `-sg`
--------------------------
`faust -norm1` prints the normalized signal form with IDs for shared
subexpressions, reads source from a PIPE, writes to STDOUT, and creates no file.
`-norm` (no 1) duplicates shared subexpressions -- 2513 bytes vs 822 on the same
patch -- and is the wrong input.  `-sg` carries the compiler's interval analysis
on every edge, which is richer, but it writes `<src>-sig.dot` next to the source
and so needs a scratch directory; worth revisiting if a check needs intervals.

Note for anyone reading older notes: on Faust 2.88.0 `-sig` means "print the
program's static signature"; the signal-graph dot flag is `-sg`.  They were
confused in an earlier draft of this work.

KNOWN MISSES
------------
"No findings" is not "safe".  `unbounded_db_gain` treats any literal `min`/`max` on
the dB path as a clamp, without working out which side it bounds, so
`max(0, threshold-level)` reads as guarded when it is not: it is the same function
as the flagged `select2` expander and renders the same +263.5 dB on quiet input
(tests/test_sig_check.py pins this miss).  Expanders written with `exp()` or with a
floor other than ma.MIN are missed too.  It also flags some patches that are fine,
such as a hand-rolled compressor or a downward gate.  Rendering is the real check.

USAGE
-----
    python bench/sig_check.py patch.dsp [more.dsp ...]
    python bench/sig_check.py --self-test
    python bench/sig_check.py --json patch.dsp
"""
from __future__ import annotations

import argparse
import json
import math
import re
import subprocess
import sys
from dataclasses import dataclass, asdict
from pathlib import Path

FAUST = "faust"
TIMEOUT_S = 20.0

# `ma.MIN` as it appears once inlined (maths.lib:276 -> single-precision FLT_MIN).
MA_MIN_LITERAL = "1.1754944e-38f"

# A multiplicative coefficient above this is a defect with no legitimate
# counterexample in this corpus.  Deliberately generous: ba.db2linear(120) is
# 1e6, and a generated plugin applying +120 dB of flat gain is broken under any
# reading, while PF-079's measured case is 2.69e36 -- thirty orders of magnitude
# clear of the line.  Set high on purpose so this cannot cry wolf; the project's
# own stated reason for report-only instruments is that a noisy gate gets
# disabled the first time it does (tools/generation_lane.py's docstring).
HUGE_GAIN_ABS = 1.0e6

_FLOAT = r"-?(?:\d+\.?\d*|\.\d+)(?:[eE][+-]?\d+)?f"
_ASSIGN_RE = re.compile(r"^\s*(ID_\d+)\s*=\s*(.+?);\s*$")
# literal on either side of a `*`, not inside a call's argument list
_MUL_LIT_RE = re.compile(rf"(?:^|[(\s])({_FLOAT})\s*\*|\*\s*({_FLOAT})(?:$|[)\s,])")
_SELECT2_RE = re.compile(r"^select2\((ID_\d+)\s*,\s*(.+?)\s*,\s*(.+?)\)$")
_CMP_RE = re.compile(r"^(.+?)\s*(>=|<=|>|<)\s*(.+?)$")
_POW10_RE = re.compile(rf"^pow\(\s*({_FLOAT})\s*,\s*(ID_\d+)\s*\)$")
_ID_REF_RE = re.compile(r"ID_\d+")
_FLOAT_ONLY_RE = re.compile(rf"^{_FLOAT}$")
_SIG_END_RE = re.compile(r"^SIG\s*=\s*\(.*\);\s*\Z", re.MULTILINE | re.DOTALL)


class NormalizeError(RuntimeError):
    """`faust -norm1` refused the program (it does not compile, or timed out)."""


@dataclass(frozen=True)
class Finding:
    code: str
    detail: str
    evidence: str

    def __str__(self) -> str:
        return f"{self.code}: {self.detail}\n    {self.evidence}"


def normalize(source: str) -> str:
    """Faust source -> normalized signal form (stdout). Raises NormalizeError."""
    try:
        p = subprocess.run(
            [FAUST, "-norm1", "-o", "/dev/null", "/dev/stdin"],
            input=source, capture_output=True, text=True, timeout=TIMEOUT_S,
            encoding="utf-8", errors="replace",
        )
    except FileNotFoundError as exc:  # no toolchain: ABSENT, never silently green
        raise NormalizeError(f"{FAUST} not on PATH") from exc
    except subprocess.TimeoutExpired as exc:
        raise NormalizeError(f"{FAUST} -norm1 timed out after {TIMEOUT_S}s") from exc
    # `-norm1` is documented as "print signals in normalized form AND EXIT", and it
    # exits 1 on success -- verified 2026-11-02 on Faust 2.88.0: rc=1, the form on
    # stdout, "Dump shared normal form finished..." on stderr. A program that does
    # not compile also exits 1, so 0 and 1 say nothing. Any other code is a crash,
    # and the form must end in its complete `SIG = (...);` line: half a form would
    # otherwise parse as a patch with nothing wrong in it.
    out = p.stdout or ""
    if p.returncode not in (0, 1) or not _SIG_END_RE.search(out):
        err = (p.stderr or out).strip()
        raise NormalizeError(
            f"{FAUST} -norm1 gave no complete normalized form "
            f"(exit {p.returncode}): {err[:300] or 'no output'}")
    return out


def parse_assignments(norm: str) -> dict[str, str]:
    """Normalized form -> {ID_n: right-hand side}, in source order."""
    out: dict[str, str] = {}
    for line in norm.splitlines():
        m = _ASSIGN_RE.match(line)
        if m:
            out[m.group(1)] = m.group(2).strip()
    return out


def _as_float(lit: str) -> float:
    return float(lit.rstrip("f"))


def _strip_parens(expr: str) -> str:
    e = expr.strip()
    while e.startswith("(") and e.endswith(")"):
        inner = e[1:-1]
        depth = 0
        for ch in inner:
            depth += (ch == "(") - (ch == ")")
            if depth < 0:
                return e
        e = inner.strip()
    return e


# ── detector 1 ───────────────────────────────────────────────────────────────
def _huge_constant_gain(assigns: dict[str, str]) -> list[Finding]:
    """A literal multiplicative coefficient of implausible magnitude.

    This is PF-079 mechanism 1 after the compiler has constant-folded the whole
    chain, which is what happens when the envelope is a literal rather than a
    live signal.  Verified against the committed `runaway_expander` fixture: the
    entire patch reduces to `2.6901682e+36f*IN[0]`, and 20*log10(2.69e36) is
    +728.6 dB -- exactly the figure docs/BUGS.md computes by hand.

    Restricted to MULTIPLICATION on purpose.  `lowpass` carries `1.92e+05f`
    (a sample-rate clamp) inside a `min()`, and `3141.5928f/ID_2` as a divisor;
    neither is a gain and neither may be flagged.
    """
    findings = []
    for ident, expr in assigns.items():
        for m in _MUL_LIT_RE.finditer(expr):
            lit = m.group(1) or m.group(2)
            if lit is None:
                continue
            val = abs(_as_float(lit))
            if val > HUGE_GAIN_ABS:
                db = 20.0 * math.log10(val) if val > 0 else float("-inf")
                findings.append(Finding(
                    "huge_constant_gain",
                    f"multiplicative coefficient {lit} (|x| = {val:.3e}, "
                    f"{db:+.1f} dB) exceeds the plausible bound {HUGE_GAIN_ABS:.0e}",
                    f"{ident} = {expr};",
                ))
                break
    return findings


# ── detector 2 ───────────────────────────────────────────────────────────────
def _backward_slice(assigns: dict[str, str], start: str) -> list[str]:
    """Every ID reachable backwards from `start` through the assignment graph."""
    seen, stack, order = {start}, [start], []
    while stack:
        cur = stack.pop()
        expr = assigns.get(cur)
        if expr is None:
            continue
        order.append(cur)
        for ref in _ID_REF_RE.findall(expr):
            if ref not in seen:
                seen.add(ref)
                stack.append(ref)
    return order


_LIT_ARG_RE = re.compile(rf"^(min|max)\(\s*(?:({_FLOAT})\s*,\s*(.+)|(.+?)\s*,\s*({_FLOAT}))\s*\)$")


def _bounds_db_excursion(assigns: dict[str, str], ident: str, floor_id: str) -> bool:
    """Does this node bound a dB value against a literal, capping the excursion?

    A `min(x, K)` caps it from above.  A `max(x, K)` caps it from below -- which
    matters just as much, and missing it was a real false positive: the Faust
    stdlib's own `co.compressor_stereo` guards its gain path with
    `max(level_db - threshold, 0.0f)`, so at the silence limit the excess clamps
    to 0, gain_db becomes 0 and `pow(10, 0)` is unity gain.  Found 2026-11-02 by
    running this module over `examples/compressor.dsp`, which it wrongly flagged
    when only `min(` counted as a clamp.  The ma.MIN floor itself is excluded --
    it is the thing being guarded against, not the guard.
    """
    if ident == floor_id:
        return False
    expr = assigns.get(ident, "")
    m = _LIT_ARG_RE.match(_strip_parens(expr))
    if not m:
        return False
    lit = m.group(2) or m.group(5)
    # The ma.MIN floor can appear more than once; never count it as a guard.
    return lit is not None and MA_MIN_LITERAL not in expr


def _unbounded_db_gain(assigns: dict[str, str]) -> list[Finding]:
    """A dB-domain gain that reaches `db2linear` with no clamp on the path.

    PF-079 mechanism 1 in the realistic case that does NOT constant-fold, i.e.
    `ba.linear2db(an.amp_follower(...))`.  Inlined, `ba.linear2db` leaves
    `log10(max(ma.MIN, X))` in the graph and `ba.db2linear` leaves
    `pow(1e+01f, 0.05f*Y)`.  The floor at ma.MIN is -758.6 dB, so any arithmetic
    between those two points that is not clamped can invert it into enormous
    positive gain.

    Verified both ways this session: the unclamped expander and a `min(24.0, ..)`
    clamped one differ by exactly one line of normalized form --
    `ID_38 = min(24.0f, ID_37);` -- so "is there a min on the backward slice"
    is precisely the discriminator.
    """
    findings = []
    for ident, expr in assigns.items():
        m = _POW10_RE.match(_strip_parens(expr))
        if not m or abs(_as_float(m.group(1)) - 10.0) > 1e-9:
            continue  # not a db2linear
        exponent = m.group(2)
        back = _backward_slice(assigns, exponent)
        floor_ids = [i for i in back
                     if MA_MIN_LITERAL in assigns.get(i, "")
                     and assigns.get(i, "").startswith("max(")]
        if not floor_ids:
            continue  # no linear2db upstream; not this defect
        for floor_id in floor_ids:
            # The clamp must sit BETWEEN the floor and the exponent, not merely
            # somewhere in the backward cone.  Learned from this module's own red
            # case: `an.amp_follower` pulls in ma.SR, which is
            # `min(1.92e+05f, max(1.0f, SR))` -- a sample-rate clamp that is not a
            # gain clamp, and which made a cone-wide `any(min)` test silently
            # miss the real defect.  "Between" = depends on the floor AND is
            # depended on by the exponent.
            between = [i for i in back if floor_id in _backward_slice(assigns, i)]
            if any(_bounds_db_excursion(assigns, i, floor_id) for i in between):
                continue  # genuinely clamped on the gain path
            findings.append(Finding(
                "unbounded_db_gain",
                "a dB value floored at ma.MIN (-758.6 dB) reaches db2linear with "
                "no min() clamp between them -- the silence limit can invert into "
                "large positive gain (PF-079 mechanism 1)",
                f"{ident} = {expr};  floor at {floor_id} = {assigns[floor_id]};",
            ))
            break
    return findings


# ── detector 3 ───────────────────────────────────────────────────────────────
def _select2_clamp_direction(assigns: dict[str, str]) -> list[Finding]:
    """A `select2` whose two arms are its own comparison's two operands.

    That shape is a clamp, and it reduces in closed form.  `select2(c, a, b)`
    yields `a` when c is FALSE and `b` when c is TRUE (that inversion relative to
    the naive reading is the whole defect -- basics.lib defines
    `ba.if(c,then,else) = select2(c,else,then)`).  So for `X > K`:

        select2(X>K, K, X)  ->  X<=K yields K, X>K yields X  ->  max(X,K)  FLOOR
        select2(X>K, X, K)  ->  X<=K yields X, X>K yields K  ->  min(X,K)  CEILING

    This reports WHICH, and the constant.  It does not report whether that was
    the right one, and must not: a noise gate wants a floor and a limiter wants a
    ceiling, both live in the `dynamics` category, and the intent exists only in
    the prompt.  ADR-027 keeps prompt-dependent judgement off the live path.
    """
    findings = []
    for ident, expr in assigns.items():
        m = _SELECT2_RE.match(_strip_parens(expr))
        if not m:
            continue
        cond_id, arm_false, arm_true = m.group(1), m.group(2).strip(), m.group(3).strip()
        cond = _strip_parens(assigns.get(cond_id, ""))
        cm = _CMP_RE.match(cond)
        if not cm:
            continue
        lhs, op, rhs = cm.group(1).strip(), cm.group(2), cm.group(3).strip()
        if {arm_false, arm_true} != {lhs, rhs}:
            continue  # arms are not the comparison's operands; not a clamp
        gt = op in (">", ">=")
        # arm_false == rhs  means "below/equal the bound yields the bound" = floor
        if gt:
            reduces = "max" if arm_false == rhs else "min"
        else:
            reduces = "min" if arm_false == rhs else "max"
        # max/min are symmetric, so report the constant side when there is one.
        bound = lhs if _FLOAT_ONLY_RE.match(lhs) else rhs
        kind = "FLOOR (raises signal up to the bound)" if reduces == "max" \
            else "CEILING (clips signal down to the bound)"
        findings.append(Finding(
            "select2_clamp_direction",
            f"reduces to {reduces}() -- a {kind}, bound {bound}. "
            "FACT, not a verdict: a gate wants a floor, a limiter a ceiling, and "
            "only the prompt knows which was asked for",
            f"{ident} = {expr};  with {cond_id} = {cond};",
        ))
    return findings


_DETECTORS = (_huge_constant_gain, _unbounded_db_gain, _select2_clamp_direction)


def check(source: str) -> list[Finding]:
    """Faust source -> structural findings. Raises NormalizeError if it won't compile."""
    assigns = parse_assignments(normalize(source))
    out: list[Finding] = []
    for det in _DETECTORS:
        out.extend(det(assigns))
    return out


# ── self-test ────────────────────────────────────────────────────────────────
# The two PF-079 fixtures are NOT re-written here -- they are imported from
# bench/render_oracle.py's own _SELF_TEST so the structural checker and the
# render oracle are held to the SAME two patches.  A second copy would drift,
# which is the failure mode this project keeps naming.
_EXTRA_FIXTURES = {
    # The non-folding form of PF-079 mechanism 1: a live envelope, so the chain
    # survives into the graph instead of collapsing to one constant.
    "nonfold_expander": (
        'import("stdfaust.lib");\n'
        'threshold = -30; ratio = 2;\n'
        'level_db = ba.linear2db(an.amp_follower(0.01));\n'
        'gain_db  = select2(level_db < threshold, 0, (threshold-level_db)*(ratio-1));\n'
        'process = *(ba.db2linear(gain_db)), *(ba.db2linear(gain_db));\n',
        {"unbounded_db_gain"},
        "RED: live-envelope expander, unclamped dB path",
    ),
    # Same patch with the one line that fixes it. The load-bearing NON-flag for
    # detector 2: if this trips, the detector is matching db2linear rather than
    # the missing clamp.
    "clamped_expander": (
        'import("stdfaust.lib");\n'
        'threshold = -30; ratio = 2;\n'
        'level_db = ba.linear2db(an.amp_follower(0.01));\n'
        'gain_db  = min(24.0, select2(level_db < threshold, 0, '
        '(threshold-level_db)*(ratio-1)));\n'
        'process = *(ba.db2linear(gain_db)), *(ba.db2linear(gain_db));\n',
        set(),
        "GREEN: identical but for min(24.0, ..) -- must NOT flag",
    ),
}

# What each render_oracle fixture must produce here. Note these are NOT the same
# verdicts the render oracle gives them: `silent`, `dead_delay` and
# `never_decays` are RED cases for the render gates and must be GREEN here,
# because this module checks for gain/clamp structure and they have none. A
# checker that flagged everything the oracle flags would be measuring nothing new.
_ORACLE_EXPECT = {
    "lowpass": set(),            # carries 1.92e+05f inside a min() -- must not flag
    "gain": set(),               # 0.5f*IN[0]
    "silent": set(),             # red for the oracle, nothing structural here
    "delay_tail": set(),         # 0.6f feedback coefficient -- THE load-bearing non-flag
    "dead_delay": set(),
    "never_decays": set(),       # red for the tail gate, not a gain defect
    "runaway_expander": {"huge_constant_gain"},
    "inverted_limiter": {"select2_clamp_direction"},
}


def _load_oracle_fixtures() -> dict[str, str]:
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import render_oracle  # noqa: E402  (deliberate: single source of the fixtures)
    return {name: src for name, (src, _e, _c) in render_oracle._SELF_TEST.items()}


def self_test() -> int:
    cases: list[tuple[str, str, set[str], str]] = []
    try:
        oracle_src = _load_oracle_fixtures()
    except Exception as exc:  # pragma: no cover
        print(f"ABSENT: could not import render_oracle fixtures: {exc}", file=sys.stderr)
        return 2
    for name, expect in _ORACLE_EXPECT.items():
        if name not in oracle_src:
            print(f"ABSENT: render_oracle._SELF_TEST no longer has '{name}' -- "
                  "fixture renamed or removed; update _ORACLE_EXPECT", file=sys.stderr)
            return 2
        cases.append((name, oracle_src[name], expect, "from render_oracle._SELF_TEST"))
    for name, (src, expect, note) in _EXTRA_FIXTURES.items():
        cases.append((name, src, expect, note))

    failures = 0
    for name, src, expect, note in cases:
        try:
            found = check(src)
        except NormalizeError as exc:
            print(f"=== {name}\n  ABSENT: {exc}", file=sys.stderr)
            return 2
        codes = {f.code for f in found}
        ok = codes == expect
        failures += not ok
        print(f"=== {name} — {note}")
        print(f"  expect {sorted(expect) or '[]'}  got {sorted(codes) or '[]'}")
        for f in found:
            print(f"    {f}")
        print(f"  -> {'PASS' if ok else 'FAIL'}")
    print("\nALL PASS" if not failures else f"\n{failures} FAILURE(S)")
    return 1 if failures else 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("files", nargs="*", type=Path, help=".dsp files to check")
    ap.add_argument("--self-test", action="store_true",
                    help="run the known-answer fixtures (includes PF-079 red cases)")
    ap.add_argument("--json", action="store_true", help="machine-readable output")
    args = ap.parse_args(argv)

    if args.self_test:
        return self_test()
    if not args.files:
        ap.error("give one or more .dsp files, or --self-test")

    report, any_found, absent = {}, False, False
    for path in args.files:
        try:
            found = check(path.read_text())
        except (NormalizeError, OSError, UnicodeDecodeError) as exc:
            report[str(path)] = {"absent": str(exc)}
            absent = True
            continue
        report[str(path)] = {"findings": [asdict(f) for f in found]}
        any_found |= bool(found)

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        for path, res in report.items():
            if "absent" in res:
                print(f"{path}: ABSENT — {res['absent']}")
                continue
            if not res["findings"]:
                print(f"{path}: no findings")
            for f in res["findings"]:
                print(f"{path}: {f['code']}: {f['detail']}\n    {f['evidence']}")
    # Report-only by design (see module docstring): a finding is not an error.
    return 2 if absent else 0


if __name__ == "__main__":
    sys.exit(main())
