"""Unit tests for bench/sig_check.py — the structural PF-079 checks.

The detectors are pure functions over a parsed normalized form, so almost
everything here runs with NO Faust toolchain, which is deliberate: CI's `test`
job has no faust (.github/workflows/test.yml), and a check whose tests can only
run on one machine is a check nobody will maintain. The handful of tests that
genuinely need the compiler are marked `integration` and run in
`tools/check.sh full`, matching tests/test_pitch_gate.py's split.

The two regression classes at the bottom are the bugs this module actually had
on the day it was written. Both passed a plausible reading of the code and were
caught only by running it against real patches, which is the project's own
stated rule about controls (CLAUDE.md: "A control counts only once it has been
seen failing").
"""
import shutil
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "bench"))
import sig_check as sc  # noqa: E402

HAS_FAUST = shutil.which("faust") is not None
needs_faust = pytest.mark.skipif(not HAS_FAUST, reason="faust not on PATH")


# ── parsing ──────────────────────────────────────────────────────────────────
def test_parse_assignments_reads_ids_and_ignores_sig():
    norm = "// Size = 2\nID_0 = 0.5f*IN[0];\nID_1 = 0.5f*IN[1];\nSIG = (ID_0, ID_1);\n"
    a = sc.parse_assignments(norm)
    assert a == {"ID_0": "0.5f*IN[0]", "ID_1": "0.5f*IN[1]"}


def test_strip_parens_leaves_unbalanced_alone():
    assert sc._strip_parens("(ID_5+1.0f)") == "ID_5+1.0f"
    # not a wrapping pair — must not be stripped into nonsense
    assert sc._strip_parens("(a)+(b)") == "(a)+(b)"


# ── detector 1: huge_constant_gain ───────────────────────────────────────────
def test_huge_gain_flags_the_pf079_folded_constant():
    # The exact normalized form of render_oracle's `runaway_expander` fixture.
    a = {"ID_0": "2.6901682e+36f*IN[0]"}
    codes = [f.code for f in sc._huge_constant_gain(a)]
    assert codes == ["huge_constant_gain"]


def test_huge_gain_reports_decibels_matching_bugs_md():
    a = {"ID_0": "2.6901682e+36f*IN[0]"}
    detail = sc._huge_constant_gain(a)[0].detail
    # docs/BUGS.md computes +728.6 dB by hand for this coefficient.
    assert "+728.6 dB" in detail


@pytest.mark.parametrize("expr", [
    "0.6f*ID_2",            # delay_tail's feedback coefficient — THE non-flag
    "0.5f*IN[0]",           # gain
    "2e+01f*ID_34",         # the 20 in 20*log10
    "0.05f*ID_37",          # the 1/20 in db2linear
    "min(1.92e+05f, ID_1)",  # ma.SR clamp: big literal, NOT a multiply
    "3141.5928f/ID_2",      # a divisor, not a gain
    "pow(1e+01f, ID_38)",   # a call argument, not a multiplicand
    "ID_12*ID_15",          # var*var
])
def test_huge_gain_does_not_flag_legitimate_coefficients(expr):
    assert sc._huge_constant_gain({"ID_X": expr}) == []


def test_huge_gain_threshold_is_the_thing_under_test(monkeypatch):
    """Raising the bound above the measured value must stop the detection.

    This is the mutation that proves the constant is load-bearing rather than
    decorative — the same reasoning render_oracle's red cases encode.
    """
    a = {"ID_0": "2.6901682e+36f*IN[0]"}
    assert sc._huge_constant_gain(a) != []
    monkeypatch.setattr(sc, "HUGE_GAIN_ABS", 1e40)
    assert sc._huge_constant_gain(a) == []


# ── detector 3: select2_clamp_direction ──────────────────────────────────────
def _limiter(arm_false, arm_true, op=">"):
    return {"ID_0": f"IN[0]{op}0.9885531f",
            "ID_1": f"select2(ID_0,{arm_false},{arm_true})"}


def test_select2_inverted_limiter_reduces_to_max_a_floor():
    """PF-079 mechanism 2. `ba.if(c,then,else) = select2(c,else,then)`, so the
    naive spelling yields max() — a floor — where a limiter needs a ceiling."""
    found = sc._select2_clamp_direction(_limiter("0.9885531f", "IN[0]"))
    assert [f.code for f in found] == ["select2_clamp_direction"]
    assert "reduces to max()" in found[0].detail
    assert "FLOOR" in found[0].detail


def test_select2_correct_limiter_reduces_to_min_a_ceiling():
    found = sc._select2_clamp_direction(_limiter("IN[0]", "0.9885531f"))
    assert "reduces to min()" in found[0].detail
    assert "CEILING" in found[0].detail
    assert "bound 0.9885531f" in found[0].detail


def test_select2_direction_inverts_with_the_comparison_operator():
    """Same arms, flipped comparison, opposite reduction. If this ever stops
    holding, the operator is being ignored and the reported direction is noise."""
    gt = sc._select2_clamp_direction(_limiter("0.9885531f", "IN[0]", ">"))[0].detail
    lt = sc._select2_clamp_direction(_limiter("0.9885531f", "IN[0]", "<"))[0].detail
    assert "max()" in gt and "min()" in lt


def test_select2_is_not_a_clamp_when_arms_are_not_the_comparison_operands():
    # A real conditional, not a clamp: arms unrelated to the compared values.
    a = {"ID_0": "IN[0]>0.5f", "ID_1": "select2(ID_0,ID_9,ID_7)"}
    assert sc._select2_clamp_direction(a) == []


def test_select2_finding_is_a_fact_not_a_verdict():
    """The module must never claim the direction is WRONG — only which it is.
    A gate wants a floor and a limiter a ceiling; the graph cannot know which."""
    detail = sc._select2_clamp_direction(_limiter("0.9885531f", "IN[0]"))[0].detail
    assert "FACT, not a verdict" in detail


# ── detector 2 regression: the two bugs this module actually had ─────────────
def test_db_gain_clamp_must_be_between_floor_and_pow_not_anywhere_upstream():
    """REGRESSION. First version asked `any(min(...) in the backward cone)`.

    `an.amp_follower` pulls in `ma.SR` = `min(1.92e+05f, max(1.0f, SR))`, a
    SAMPLE-RATE clamp sitting in the cone but not on the gain path. That made the
    detector silently miss PF-079's live-envelope case. The clamp has to lie
    BETWEEN the ma.MIN floor and the db2linear.
    """
    a = {
        # the unrelated sample-rate clamp, reachable but off the gain path
        "ID_1": "float(fSamplingFreq)",
        "ID_2": "max(1.0f, ID_1)",
        "ID_3": f"min(1.92e+05f, ID_2)",
        "ID_4": "ID_3*0.01f",
        # the gain path proper: floored at ma.MIN, never clamped
        "ID_32": "ID_4+IN[0]",
        "ID_33": f"max({sc.MA_MIN_LITERAL}, ID_32)",
        "ID_34": "log10(ID_33)",
        "ID_35": "2e+01f*ID_34",
        "ID_36": "-3e+01f-ID_35",
        "ID_38": "0.05f*ID_36",
        "ID_39": "pow(1e+01f, ID_38)",
    }
    assert [f.code for f in sc._unbounded_db_gain(a)] == ["unbounded_db_gain"]


def test_db_gain_accepts_max_against_a_literal_as_a_clamp():
    """REGRESSION. Second version accepted only `min(` as a clamp, and so
    flagged the Faust stdlib's own `co.compressor_stereo` — found by running
    this module over examples/compressor.dsp.

    The stdlib guards its gain path with `max(level_db - threshold, 0.0f)`: at
    the silence limit the excess clamps to 0, gain_db becomes 0, and
    `pow(10, 0)` is unity. A floor against a literal bounds the excursion just
    as a ceiling does.
    """
    a = {
        "ID_52": f"max({sc.MA_MIN_LITERAL}, ID_51)",
        "ID_53": "log10(ID_52)",
        "ID_54": "2e+01f*ID_53",
        "ID_56": "ID_54-ID_55",
        "ID_57": "max(ID_56, 0.0f)",   # <- the stdlib's guard
        "ID_58": "ID_18*ID_57",
        "ID_67": "0.05f*ID_58",
        "ID_68": "pow(1e+01f, ID_67)",
    }
    assert sc._unbounded_db_gain(a) == []


def test_db_gain_min_clamp_also_accepted():
    a = {
        "ID_33": f"max({sc.MA_MIN_LITERAL}, ID_32)",
        "ID_34": "log10(ID_33)",
        "ID_36": "2e+01f*ID_34",
        "ID_37": "min(24.0f, ID_36)",
        "ID_38": "0.05f*ID_37",
        "ID_39": "pow(1e+01f, ID_38)",
    }
    assert sc._unbounded_db_gain(a) == []


def test_db_gain_ignores_db2linear_with_no_linear2db_upstream():
    """A plain dB slider through db2linear is not this defect — it is bounded by
    the slider's own declared range, and flagging it would fire on every
    EQ in the corpus (host/tests/ui_fixtures/08_effect_midrange.dsp has four)."""
    a = {"ID_5": "0.05f*ID_4", "ID_6": "pow(1e+01f, ID_5)", "ID_4": "hslider_value"}
    assert sc._unbounded_db_gain(a) == []


def test_ma_min_floor_is_never_itself_counted_as_the_guard():
    a = {"ID_33": f"max({sc.MA_MIN_LITERAL}, ID_32)"}
    assert sc._bounds_db_excursion(a, "ID_33", "ID_33") is False
    # even when it is not the designated floor node, the ma.MIN max is the
    # thing being guarded against and must not read as the guard
    assert sc._bounds_db_excursion(a, "ID_33", "ID_99") is False


# ── toolchain-backed ─────────────────────────────────────────────────────────
def _fake_faust(monkeypatch, tmp_path, body):
    fake = tmp_path / "faust"
    fake.write_text("#!/bin/sh\n" + body)
    fake.chmod(0o755)
    monkeypatch.setattr(sc, "FAUST", str(fake))
    patch = tmp_path / "p.dsp"
    patch.write_text("process = _;")
    return str(patch)


@pytest.mark.parametrize("body", [
    "echo 'ID_0 = 0.5f*IN[0];'; echo 'SIG = (partial'; kill -SEGV $$",
    "echo 'ID_0 = 0.5f*IN[0];'; echo 'SIG = (ID_0);'; kill -SEGV $$",
    "echo 'ID_0 = 0.5f*IN[0];'; exit 1",
    "echo 'syntax error' >&2; exit 1",
], ids=["crash-mid-line", "crash-after-form", "form-without-end", "does-not-compile"])
def test_a_faust_failure_is_never_reported_as_clean(monkeypatch, tmp_path, capsys, body):
    assert sc.main([_fake_faust(monkeypatch, tmp_path, body)]) == 2
    out = capsys.readouterr().out
    assert "ABSENT" in out and "no findings" not in out


def test_a_complete_form_with_exit_1_is_a_result(monkeypatch, tmp_path, capsys):
    patch = _fake_faust(monkeypatch, tmp_path,
                        "echo 'ID_0 = 0.5f*IN[0];'; echo 'SIG = (ID_0);'; exit 1")
    assert sc.main([patch]) == 0
    assert "no findings" in capsys.readouterr().out


def test_a_missing_toolchain_is_never_reported_as_clean(monkeypatch, tmp_path, capsys):
    patch = _fake_faust(monkeypatch, tmp_path, "")
    monkeypatch.setattr(sc, "FAUST", str(tmp_path / "nowhere"))
    assert sc.main([patch]) == 2
    assert "ABSENT" in capsys.readouterr().out


def test_an_unreadable_file_does_not_stop_the_batch(monkeypatch, tmp_path, capsys):
    good = _fake_faust(monkeypatch, tmp_path,
                       "echo 'ID_0 = 0.5f*IN[0];'; echo 'SIG = (ID_0);'; exit 1")
    binary = tmp_path / "b.dsp"
    binary.write_bytes(b"\xff\xfe\x00")
    assert sc.main([str(tmp_path / "gone.dsp"), str(binary), good]) == 2
    out = capsys.readouterr().out
    assert out.count("ABSENT") == 2 and "no findings" in out


@needs_faust
@pytest.mark.integration
@pytest.mark.xfail(strict=True, reason="known miss: max() counts as a clamp on either side")
def test_max_spelled_expander_is_flagged_like_its_select2_twin():
    assert sc.check(
        'import("stdfaust.lib");\n'
        'level_db = ba.linear2db(an.amp_follower(0.01));\n'
        'gain_db = max(0, -30 - level_db);\n'
        'process = *(ba.db2linear(gain_db));\n')


@needs_faust
@pytest.mark.integration
def test_self_test_passes_end_to_end():
    assert sc.self_test() == 0


@needs_faust
@pytest.mark.integration
def test_normalize_raises_on_a_program_that_does_not_compile():
    with pytest.raises(sc.NormalizeError):
        sc.normalize("process = not_a_real_function(;")


@needs_faust
@pytest.mark.integration
def test_normalize_succeeds_despite_faust_exiting_nonzero():
    """`faust -norm1` is "print ... and exit" and exits 1 ON SUCCESS (verified on
    2.88.0). Testing the return code instead of the output made every patch read
    as ABSENT. This is that bug, pinned."""
    out = sc.normalize('import("stdfaust.lib");\nprocess = _*0.5, _*0.5;')
    assert "ID_0 = 0.5f*IN[0];" in out


@needs_faust
@pytest.mark.integration
def test_repo_reference_patches_are_clean():
    """No finding on any committed reference patch. A structural check that fires
    on the project's own examples would be turned off within a week."""
    root = Path(__file__).resolve().parent.parent
    patches = sorted((root / "examples").glob("*.dsp")) + \
        sorted((root / "bench" / "eval_fixtures").glob("*.dsp"))
    assert patches, "no reference patches found — test is not measuring anything"
    offenders = {p.name: [f.code for f in sc.check(p.read_text())] for p in patches}
    assert {k: v for k, v in offenders.items() if v} == {}
