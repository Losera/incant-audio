#!/usr/bin/env python3
"""Compare CLAUDE.md's "The machine this is built on" block against the installed tools.

WHY THIS EXISTS
---------------
That block opens by promising "Every number here is read from the installed tool, not
recalled." It has broken that promise three times:

  2026-07-27 → 07-30   lagged four upgrades
  2026-09-07           re-verified by hand
  2026-11-02           stale on SIX of eight axes — kernel, nvidia driver, Faust, LLVM,
                       CMake, Python. Only Ninja and libsndfile were still right.

This is a rolling-release Arch box, so the block rots on roughly a six-week cycle, and
"re-read it by hand" has now failed as a control three times. The numbers are not trivia:
CLAUDE.md's own rationale is that when a version here moves, the generated Faust and the
measured audio move with it.

REPORT-ONLY, AND DELIBERATELY NOT IN tools/check.sh
---------------------------------------------------
`/orient` prints the drift every session (the same place the CI banner lives, for the same
reason — a control that reports to nobody is this project's signature defect). But a GATE
here would be wrong in both directions:

  * it would go red on any `pacman -Syu`, on a tree nobody touched, and
  * it would be permanently red in CI's container, whose versions are unrelated to this box.

That is precisely how a control gets commented out (COLLABORATION.md §9). So `--check`
exits non-zero only when a human asks it to; the default is a report.

Usage:
    python3 tools/check_toolchain_doc.py            # report (exit 0 even on drift)
    python3 tools/check_toolchain_doc.py --check     # exit 1 on drift, for a deliberate run
    python3 tools/check_toolchain_doc.py --json
"""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CLAUDE_MD = ROOT / "CLAUDE.md"

# The env seam, mirroring PLUGINFORGE_CI_RUNS_JSON in tools/status_digest.sh: a JSON
# object of {axis: version} substitutes for probing, so a test can drive every branch
# without an Arch box and without mutating the machine.
SEAM = "PLUGINFORGE_TOOLCHAIN_JSON"


def _run(*cmd: str) -> str:
    try:
        p = subprocess.run(cmd, capture_output=True, text=True, timeout=15)
    except (FileNotFoundError, subprocess.TimeoutExpired, OSError):
        return ""
    # A failing tool can still print a version ("needs libfoo 2.88.0"). That is a
    # failure to measure, so report nothing and let compare() say "unreadable".
    if p.returncode != 0:
        return ""
    return (p.stdout or "") + (p.stderr or "")


def _first_version(text: str) -> str:
    m = re.search(r"\d+\.\d+[\w.\-]*", text)
    return m.group(0) if m else ""


# Each axis: how to probe it, and how to find its number in the prose.
#
# PARSING HAZARD, and the reason every pattern below demands the bold-or-bare form
# immediately after the tool's NAME: the block legitimately contains HISTORICAL numbers
# inside correction parentheticals -- "*(Kernel and driver corrected 2026-11-02; they read
# 7.1.8-arch1-3 and 610.57.04.)*" and '*(... this said "LLVM 22.1.8" ...)*'. A regex that
# just grabbed the first version-shaped token near the word would read the correction note
# as the claim and report everything as green forever. Blockquote lines are skipped for the
# same reason -- they carry a sibling branch's numbers.
AXES: dict[str, dict] = {
    "kernel": {
        "probe": lambda: _run("uname", "-r").strip(),
        "pattern": r"Kernel\s+\*{0,2}([0-9][\w.\-]*)",
    },
    "nvidia": {
        "probe": lambda: _first_version(
            _run("nvidia-smi", "--query-gpu=driver_version", "--format=csv,noheader")),
        "pattern": r"driver\s+\*{0,2}([0-9][\w.\-]*)",
    },
    "faust": {
        "probe": lambda: _first_version(_run("faust", "--version")),
        "pattern": r"\*{0,2}Faust\s+([0-9][\w.]*)",
    },
    "llvm": {
        "probe": lambda: _first_version(_run("llvm-config", "--version")),
        "pattern": r"\*{0,2}LLVM\s+([0-9][\w.]*)",
    },
    "cmake": {
        "probe": lambda: _first_version(_run("cmake", "--version")),
        "pattern": r"CMake\s+\*{0,2}([0-9][\w.]*)",
    },
    "ninja": {
        "probe": lambda: _first_version(_run("ninja", "--version")),
        "pattern": r"Ninja\s+\*{0,2}([0-9][\w.]*)",
    },
    "python": {
        "probe": lambda: _first_version(_run(sys.executable, "--version")),
        "pattern": r"Python\s+\*{0,2}([0-9][\w.]*)",
    },
    "libsndfile": {
        "probe": lambda: _first_version(_run("pkg-config", "--modversion", "sndfile")),
        "pattern": r"libsndfile\s+\*{0,2}([0-9][\w.]*)",
    },
}


def machine_block(text: str) -> str:
    """The '## The machine this is built on' section, with the two things that are
    version-shaped but are NOT this block's claim removed.

    Scoped to the section so a version mentioned elsewhere in CLAUDE.md (the Stack list
    says "JUCE 7", for instance) cannot be mistaken for this block's claim. Then:

    1. `*(…)*` italic parentheticals are dropped. This project writes corrections in
       that form -- "*(Kernel and driver corrected 2026-11-02; they read 7.1.8-arch1-3
       and 610.57.04.)*" -- so they are full of HISTORICAL numbers, spelled with the
       tool's own name beside them. Since the patterns below use `re.search` (first
       match wins), a correction note appearing before its claim would be read AS the
       claim, and the checker would then report everything green forever. Caught by
       `test_a_correction_parenthetical_is_not_mistaken_for_the_claim` -- which only
       caught it after that fixture was strengthened to put the note first; the
       original fixture passed against a deliberately-broken parser because the real
       file happens to order claims before their notes. Do not rely on that ordering.
    2. `>` blockquote lines are dropped. They describe OTHER BRANCHES -- on 2026-11-02
       CLAUDE.md carried a note that the Faust line was corrected on
       `task/sig-check-and-diversity`, with that branch's number in it.
    """
    m = re.search(
        r"^##\s*The machine this is built on\s*$(.*?)(?=^##\s)", text, re.S | re.M)
    body = m.group(1) if m else ""
    return "\n".join(_strip_notes(
        ln for ln in body.splitlines() if not ln.lstrip().startswith(">")))


_NOTE_WORDS = re.compile(
    r"(?i)\b(corrected|previously|this said|they read|had said|used to say)\b")


def _strip_notes(lines) -> list[str]:
    """Drop lines that are correction notes, by KEYWORD -- not by parsing emphasis.

    Two span-based attempts failed here, and the reason is worth keeping so nobody
    tries a third:

      * `re.sub(r"\\*\\(.*?\\)\\*", …)` -- one real note in this block ends
        "…not a checkout).*", i.e. a period BETWEEN the paren and the closing
        asterisk, because `).` is prose and `*` is the emphasis delimiter. The
        non-greedy span therefore runs past that note's own end and closes on the
        NEXT note's `)*`.
      * a line-wise `*(` … `)*` scanner -- fails for exactly the same reason: it
        never sees a terminator on that line and keeps consuming.

    Both silently swallowed the CMake / Ninja / Python / libsndfile claims, turning
    four axes "undeclared" -- i.e. unchecked, while still reporting success. A
    checker that quietly stops checking is worse than no checker.

    Keyword matching needs no balanced delimiters and degrades safely: the worst
    case is dropping one prose line that happens to say "corrected", which costs a
    claim only if a claim shares that line -- and in this block they never do, since
    corrections are written as their own trailing note. The patterns additionally
    require a DIGIT right after the tool name, so surviving prose like
    "a CMake **build** directory" cannot be read as a version.
    """
    return [ln for ln in lines if not _NOTE_WORDS.search(ln)]


def declared(text: str | None = None) -> dict[str, str]:
    block = machine_block(text if text is not None else CLAUDE_MD.read_text())
    out = {}
    for axis, spec in AXES.items():
        m = re.search(spec["pattern"], block)
        out[axis] = m.group(1) if m else ""
    return out


def installed() -> dict[str, str]:
    seam = os.environ.get(SEAM)
    if seam:
        try:
            return {k: str(v) for k, v in json.loads(seam).items()}
        except (ValueError, AttributeError):
            return {}
    return {axis: spec["probe"]() for axis, spec in AXES.items()}


def compare(doc: dict[str, str], real: dict[str, str]) -> list[dict]:
    """-> rows, each {axis, declared, installed, verdict}.

    `unreadable` is reported, never silently skipped: a tool we could not probe is a
    failure to measure, which is not the same as agreement. Same rule as
    tools/status_digest.sh's STALENESS UNKNOWN.
    """
    rows = []
    for axis in AXES:
        d, r = doc.get(axis, ""), real.get(axis, "")
        if not d:
            verdict = "undeclared"
        elif not r:
            verdict = "unreadable"
        elif d == r:
            verdict = "ok"
        else:
            verdict = "DRIFT"
        rows.append({"axis": axis, "declared": d, "installed": r, "verdict": verdict})
    return rows


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true",
                    help="exit 1 if any axis drifted (for a deliberate run, not a gate)")
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--quiet-when-clean", action="store_true",
                    help="print nothing when every axis agrees (for /orient)")
    args = ap.parse_args(argv)

    if not CLAUDE_MD.exists():
        print("TOOLCHAIN DOC UNKNOWN — CLAUDE.md is missing.", file=sys.stderr)
        return 1 if args.check else 0

    rows = compare(declared(), installed())
    bad = [r for r in rows if r["verdict"] not in ("ok",)]

    if args.json:
        print(json.dumps({"rows": rows, "drift": [r["axis"] for r in bad]}, indent=2))
    elif bad or not args.quiet_when_clean:
        if bad:
            print(f"**CLAUDE.md's toolchain block has drifted on {len(bad)} of "
                  f"{len(rows)} axes** — it promises every number is read from the "
                  f"installed tool:")
            for r in bad:
                if r["verdict"] == "DRIFT":
                    print(f"  - {r['axis']}: says {r['declared']}, installed is {r['installed']}")
                elif r["verdict"] == "unreadable":
                    print(f"  - {r['axis']}: says {r['declared']}, could not read the installed tool")
                else:
                    print(f"  - {r['axis']}: no number found in CLAUDE.md")
        else:
            print(f"CLAUDE.md's toolchain block agrees with all {len(rows)} installed tools.")

    return 1 if (args.check and bad) else 0


if __name__ == "__main__":
    sys.exit(main())
