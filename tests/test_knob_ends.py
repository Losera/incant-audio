"""PF-085: a patch that breaks at one end of a knob gets one repair, then plays with a warning."""
import ctypes
import json
import re
import subprocess
import sys
import time
from pathlib import Path
from unittest.mock import patch

import pytest

import generate
import knob_ends
import providers

try:
    knob_ends._library()
    HAS_FAUST = True
except OSError:
    HAS_FAUST = False
needs_faust = pytest.mark.skipif(not HAS_FAUST, reason="libfaust is not installed")

Q_AT_ZERO = ('import("stdfaust.lib"); q = hslider("Squelch", 0.5, 0, 1, 0.01);'
             "process = _ / q, _;")


@needs_faust
@pytest.mark.parametrize("code, status, says", [
    ("process = _, _;", "safe", None),
    ('process = _ * hslider("Level", 0.5, 0, 1, 0.01), _;', "safe", None),
    (Q_AT_ZERO, "unsafe", 'with "Squelch" at its lowest (0), the output is not a number'),
    ('process = (+ ~ *(hslider("Feedback", 0.5, 0, 1.1, 0.01))), _;', "unsafe",
     'with "Feedback" at its highest (1.1), the output goes far above full scale'),
    ('process = _ / nentry("Steps", 1, 0, 4, 1), _;', "unsafe", 'with "Steps" at its lowest'),
    ('process = _ / (1 - checkbox("Bypass")), _;', "unsafe", 'with "Bypass" at its highest'),
    # The voice controls belong to notes, so gain is never played at its lowest, 0.
    ('import("stdfaust.lib"); process = button("gate") * os.osc(hslider("freq", 440, 20, 2000, 1)) / 9'
     ' / hslider("gain", 0.5, 0, 1, 0.01);', "safe", None),
    # The plugin plays this one (PF-101), so it is no fault, but it can't be checked here.
    ('process = _ * (7 % int(hslider("Div", 1, 0, 4, 1))), _;', "unchecked", "% by 0"),
    ("process = nonsense;", "unchecked", "did not compile"),
    # A repair like these must not pass for a good patch. One needs its input, one is a constant.
    ("process = _ * 0, _ * 0;", "unchecked", "no sound"),
    ('process = !, ! : hslider("Level", 0.5, 0, 1, 0.01) <: _, _;', "unchecked", "no sound"),
    ('process = _ * checkbox("On"), _;', "safe", None),
    # An echo that grows by 5% every 50 ms takes about four seconds to get loud.
    ('process = (+ ~ (@(2399) : *(hslider("Feedback", 0.5, 0, 1.05, 0.01)))), _;', "unsafe",
     'with "Feedback" at its highest (1.05)'),
    # One bad sample in the middle of a block. A NaN is easy to pass over with max().
    ('process = _, sqrt(0.5 - ((+(1) ~ _) == 100) * hslider("K", 0, 0, 1, 1));', "unsafe",
     'with "K" at its highest (1), the output is not a number'),
    # "key" is a note number and "vel" goes to 127: 220 would be far off the keyboard.
    ('import("stdfaust.lib"); process = os.sawtooth(ba.midikey2hz(hslider("key", 60, 0, 127, 1)))'
     ' * (hslider("vel", 100, 0, 127, 1) / 127) * button("gate") <: _, _;', "safe", None),
])
def test_it_finds_what_breaks_and_where(code, status, says):
    found = knob_ends.check(code)
    assert found["status"] == status, found
    if says:
        assert says in found["why"][0]
    if status == "unsafe":
        assert len(found["why"]) == 1, "the other settings are fine"


# These three break inside Faust's own band filters, and a later library than 2.70.3's
# (filters.lib 1.3.0) no longer does. Checked on Faust 2.95.5: with its own library (1.13.7)
# these three are fine and the other four are caught, with the old library all seven are.
FAUST_FIXED = [("groq_20260831", "filters-03", "L2"), ("groq_20260831", "generative-04", "L0"),
               ("ollama_20260828", "filters-03", "L2")]


def filters_version():
    text = Path("/usr/share/faust/filters.lib").read_text()
    return tuple(int(n) for n in re.search(r'declare version "([\d.]+)"', text)[1].split("."))


@needs_faust
@pytest.mark.parametrize("archive, effect, tier", [
    ("groq_20260831", "filters-01", "L2"), ("groq_20260831", "filters-01", "L3"),
    *FAUST_FIXED, ("ollama_20260828", "filters-01", "L4"), ("ollama_20260828", "generative-03", "L3")])
def test_the_saved_patches_that_break_at_a_knobs_end(archive, effect, tier):
    """Real model output. Each is fine where its knobs start, which is all the render check plays."""
    path = Path(__file__).parent.parent / f"bench/results/efficacy/efficacy_{archive}.json"
    code = next(x["code"] for x in json.loads(path.read_text())
                if (x["effect_id"], x["tier"]) == (effect, tier))
    found = knob_ends.check(code)
    if (archive, effect, tier) in FAUST_FIXED and filters_version() > (1, 3, 0) and found["status"] == "safe":
        return
    assert found["status"] == "unsafe" and "where it starts" not in found["why"][0], found


def test_no_libfaust_or_no_time_is_not_a_verdict(tmp_path):
    assert knob_ends.check("process = _;", timeout=0)["status"] == "unchecked"
    with patch.object(ctypes, "CDLL", side_effect=OSError), pytest.raises(OSError, match="not installed"):
        knob_ends._library()


# As the check itself starts, and then a crash. If crashes are dumped, this isn't in time.
CRASH = f"sys.path.insert(0, {str(Path(knob_ends.__file__).parent)!r}); import knob_ends; knob_ends._limits(); os.kill(os.getpid(), 11)"


@pytest.mark.parametrize("body, status, says", [
    ("import os, sys; print('{\"at\": \"here\"}', flush=True); " + CRASH, "unsafe", "here, it crashes"),
    ("import os, sys; " + CRASH, "unchecked", "stopped early"),
    ("print('{\"at\": \"here\"}', flush=True); import time; time.sleep(30)", "unchecked", "too long"),
    ("print('{\"at\": \"a\"}\\n{\"found\": \"b\"}', flush=True); import time; time.sleep(30)", "unsafe", "a, b"),
])
def test_a_crash_or_a_hang_in_the_check(tmp_path, body, status, says):
    child = tmp_path / "child.py"
    child.write_text(body)
    with patch.object(knob_ends, "__file__", str(child)):
        found = knob_ends.check("process = _;", timeout=1)
    assert (found["status"], says in found["why"][0]) == (status, True), found


@needs_faust
def test_a_crash_while_the_check_closes_is_not_the_patchs(tmp_path, monkeypatch):
    """PF-108. Everything was heard by then, and the last setting got the blame."""
    # Python runs this file as it starts, so the real check crashes as it closes.
    (tmp_path / "sitecustomize.py").write_text("import atexit, os\natexit.register(lambda: os.kill(os.getpid(), 11))\n")
    monkeypatch.setenv("PYTHONPATH", str(tmp_path))
    assert subprocess.run([sys.executable, "-c", ""]).returncode < 0, "this Python should crash as it closes"
    found = knob_ends.check('process = _ * hslider("Level", 0.5, 0, 1, 0.01), _;')
    assert found == {"status": "safe", "why": []}


def test_a_crash_in_the_check_is_never_dumped():
    """Asked of the kernel, because only some computers have a dump that is slow."""
    PR_GET_DUMPABLE = 3
    asked = subprocess.run([sys.executable, "-c", f"import ctypes, knob_ends; knob_ends._limits(); "
                            f"print(ctypes.CDLL(None).prctl({PR_GET_DUMPABLE}, 0, 0, 0, 0))"],
                           cwd=Path(knob_ends.__file__).parent, capture_output=True, text=True)
    assert asked.stdout.strip() == "0", asked


@pytest.mark.skipif(not Path("/proc/self/limits").exists(), reason="no /proc")
def test_the_check_sets_its_limits_before_it_plays_anything():
    with subprocess.Popen([sys.executable, knob_ends.__file__], stdin=subprocess.PIPE,
                          stdout=subprocess.DEVNULL) as child:   # it waits for a patch
        for _ in range(100):
            limits = Path(f"/proc/{child.pid}/limits").read_text()
            if limited := re.search(r"Max cpu time +30 ", limits):
                break
            time.sleep(0.05)
        child.kill()
    assert limited, limits


SAFE = {"status": "safe", "why": []}
BAD = {"status": "unsafe", "why": ['with "Q" at its lowest (0), x']}
TWO = {"status": "unsafe", "why": ['with "Q" at its lowest (0), x', 'with "R" at its lowest (0), x']}
BAD_FROM_START = {"status": "unsafe", "why": [knob_ends.START + ", x"]}
CRASHES = {"status": "unsafe", "why": [f'with "Q" at its lowest (0), {knob_ends.CRASH}']}
CUT_SHORT = {"status": "unsafe", "why": ['with "Q" at its lowest (0), x', knob_ends.CUT_SHORT]}
SILENT = {"status": "safe", "why": [], "silent": True}
UNCHECKED = {"status": "unchecked", "why": ["?"]}


@needs_faust
def test_a_patch_that_swells_slowly_is_still_checked_to_its_last_knob():
    knobs = " + ".join(f'hslider("K{i}", 0, 0, 0.001, 0.0001)' for i in range(20))
    swell = 'import("stdfaust.lib"); process = _ * (1 + os.osc(0.05)) * 0.3 * (1 + ' + knobs + ")"
    assert knob_ends.check(swell + ", _;")["status"] == "safe"
    found = knob_ends.check(swell + ' / hslider("Last", 1, 0, 1, 0.1), _;')
    assert [why[:27] for why in found["why"]] == ['with "Last" at its lowest (0'[:27]]


@needs_faust
def test_silence_where_the_knobs_start_is_told_apart():
    assert knob_ends.check('process = _ * checkbox("On"), _;').get("silent") is None
    assert knob_ends.check('process = _ * checkbox("On"), _ * checkbox("On");') == SILENT
    assert knob_ends.check("process = _ * 200, _ * 200;").get("silent") is None   # far too loud isn't silent
    assert knob_ends.check("process = 100, _;").get("silent") is None   # whichever channel it is
    # Too loud, and never anything but a constant: that is no reason to say it ran out of time.
    constant = knob_ends.check('process = !, ! : hslider("Level", 0.5, 0, 100, 1) <: _, _;')
    assert constant == {"status": "unsafe", "silent": True,
                        "why": ['with "Level" at its highest (100), the output goes far above full scale']}


def run(replies, checks, valid=(True, ""), **request):
    """replies: what the model writes each time (or raises). Returns (response, model calls)."""
    with patch.object(generate, "generate_faust", side_effect=replies) as model, \
         patch.object(generate, "validate_faust", side_effect=[(True, ""), valid]), \
         patch.object(knob_ends, "check", side_effect=checks):
        return generate.generate_json({"prompt": "a filter", "provider": "anthropic", **request}), model


def test_a_good_patch_costs_one_call():
    response, model = run(["a"], [SAFE])
    assert (response["faust_code"], response["knob_check"], model.call_count) == ("a", SAFE, 1)


def test_the_model_is_told_what_breaks_and_shown_its_program():
    response, model = run(["a", "b"], [BAD, SAFE])
    assert (response["faust_code"], response["attempts"], response["knob_check"]) == ("b", 2, SAFE)
    second = model.call_args
    assert second.kwargs["failed_source"] == "a"
    assert second.args[1] == knob_ends.BREAKS + 'with "Q" at its lowest (0), x.'


def test_it_is_not_told_that_the_compiler_failed():
    text = knob_ends.BREAKS + "the output is not a number."
    with patch.object(generate, "_call_api", return_value="") as api:
        generate.generate_faust("a filter", text, provider="anthropic", kind="effect")
    assert "Fix your previous output. It compiles, but" in api.call_args.args[0]
    assert "compiler error" not in api.call_args.args[0]


@pytest.mark.parametrize("first, repair, plays", [
    (BAD, SAFE, "b"), (BAD_FROM_START, BAD, "b"), (CRASHES, BAD, "b"), (CRASHES, BAD_FROM_START, "b"),
    # In doubt, the user keeps the patch that is known to work until a knob gets there.
    (BAD, BAD, "a"), (TWO, BAD, "a"), (TWO, BAD_FROM_START, "a"), (TWO, CRASHES, "a"),
    (BAD, SILENT, "a"), (BAD_FROM_START, SILENT, "a"), (BAD, UNCHECKED, "a"), (BAD_FROM_START, UNCHECKED, "a"), (BAD_FROM_START, CUT_SHORT, "a")])
def test_a_repair_has_to_be_certainly_better(first, repair, plays):
    response, model = run(["a", "b"], [first, repair])
    assert response["success"] and response["faust_code"] == plays and model.call_count == 2
    assert response["knob_check"] == (repair if plays == "b" else first)


@pytest.mark.parametrize("second, checks, valid", [
    (providers.RateLimited("busy"), [BAD], (True, "")),
    (providers.BudgetExhausted("late"), [BAD], (True, "")),
    (providers.OutputTruncated("long"), [BAD], (True, "")),
    (RuntimeError("no network"), [BAD], (True, "")),
    ("b", [BAD, SAFE], (False, "syntax error")),
    ("b", [BAD, OSError("disk full")], (True, "")),
])
def test_whatever_goes_wrong_in_the_repair_the_user_keeps_the_first(second, checks, valid):
    response, model = run(["a", second], checks, valid)
    assert response["success"] and response["reason"] == "ok"
    assert (response["faust_code"], response["knob_check"], response["attempts"]) == ("a", BAD, 2)
    assert model.call_count == 2


# A failure keeps the patch that is playing. A silent repair would take its place.
@pytest.mark.parametrize("repair", [CRASHES, SILENT])
def test_a_patch_that_crashes_is_not_handed_over(repair):
    response, _ = run(["a", "b"], [CRASHES, repair])
    assert not response["success"] and response["faust_code"] is None and "crashes" in response["error"]


def test_no_attempt_or_time_left_means_no_repair():
    response, model = run(["a"], [BAD], max_retries=1)
    assert (response["faust_code"], response["knob_check"], model.call_count) == ("a", BAD, 1)
    spent = providers.Budget(total=0.0, per_attempt_cap=1.0)
    response, model = run(["a"], [BAD], budget=spent)
    assert (response["faust_code"], model.call_count) == ("a", 1)


def test_the_check_gets_only_the_time_that_is_left():
    with patch.object(knob_ends.subprocess, "run", side_effect=OSError) as child:
        knob_ends.check("x", timeout=3)
        assert child.call_args.kwargs["timeout"] == 3
        knob_ends.check("x", timeout=100)
        assert child.call_args.kwargs["timeout"] == knob_ends.TIMEOUT_S
    with patch.object(generate, "generate_faust", return_value="a"), \
         patch.object(generate, "validate_faust", return_value=(True, "")), \
         patch.object(knob_ends, "check", return_value=SAFE) as check:
        generate.generate_json({"prompt": "x", "budget": providers.Budget(total=5.0, per_attempt_cap=1.0)})
    assert 0 < check.call_args.args[1] <= 5
