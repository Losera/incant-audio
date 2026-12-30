"""PF-085: a patch that breaks at one end of a knob gets one repair, then plays with a warning."""
import ctypes
import json
from pathlib import Path
from unittest.mock import patch

import pytest

import error_classes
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
     'with "Feedback" at its highest (1.1), the output runs away far above full scale'),
    ('process = _ / nentry("Steps", 1, 0, 4, 1), _;', "unsafe", 'with "Steps" at its lowest'),
    ('process = _ / (1 - checkbox("Bypass")), _;', "unsafe", 'with "Bypass" at its highest'),
    # The voice controls belong to notes, so gain is never played at its lowest, 0.
    ('process = button("gate") * hslider("freq", 440, 20, 2000, 1) / 2000 / hslider("gain", 0.5, 0, 1, 0.01);',
     "safe", None),
    # The plugin plays this one (PF-101), so it is no fault, but it can't be checked here.
    ('process = _ * (7 % int(hslider("Div", 1, 0, 4, 1))), _;', "unchecked", "% by 0"),
    ("process = nonsense;", "unchecked", "did not compile"),
])
def test_it_finds_what_breaks_and_where(code, status, says):
    found = knob_ends.check(code)
    assert found["status"] == status, found
    if says:
        assert says in found["why"][0]
    if status == "unsafe":
        assert len(found["why"]) == 1, "the other settings are fine"


@needs_faust
@pytest.mark.parametrize("archive, effect, tier", [
    ("groq_20260831", "filters-01", "L2"), ("groq_20260831", "filters-01", "L3"),
    ("groq_20260831", "filters-03", "L2"), ("groq_20260831", "generative-04", "L0"),
    ("ollama_20260828", "filters-01", "L4"), ("ollama_20260828", "filters-03", "L2"),
    ("ollama_20260828", "generative-03", "L3")])
def test_the_saved_patches_that_break_at_a_knobs_end(archive, effect, tier):
    """Real model output. Each is fine where its knobs start, which is all the render check plays."""
    path = Path(__file__).parent.parent / f"bench/results/efficacy/efficacy_{archive}.json"
    code = next(x["code"] for x in json.loads(path.read_text())
                if (x["effect_id"], x["tier"]) == (effect, tier))
    found = knob_ends.check(code)
    assert found["status"] == "unsafe" and "where it starts" not in found["why"][0], found


def test_no_libfaust_or_no_time_is_not_a_verdict(tmp_path):
    assert knob_ends.check("process = _;", timeout=0)["status"] == "unchecked"
    with patch.object(ctypes, "CDLL", side_effect=OSError), pytest.raises(OSError, match="not installed"):
        knob_ends._library()


@pytest.mark.parametrize("body, status, says", [
    ("print('{\"at\": \"here\"}', flush=True); import os; os.kill(os.getpid(), 11)", "unsafe", "here, it crashes"),
    ("import os; os.kill(os.getpid(), 11)", "unchecked", "stopped early"),
    ("print('{\"at\": \"here\"}', flush=True); import time; time.sleep(30)", "unchecked", "too long"),
    ("print('{\"at\": \"a\"}\\n{\"found\": \"b\"}', flush=True); import time; time.sleep(30)", "unsafe", "a, b"),
])
def test_a_crash_or_a_hang_in_the_check(tmp_path, body, status, says):
    child = tmp_path / "child.py"
    child.write_text(body)
    with patch.object(knob_ends, "__file__", str(child)):
        found = knob_ends.check("process = _;", timeout=1)
    assert (found["status"], says in found["why"][0]) == (status, True), found


SAFE, BAD = {"status": "safe", "why": []}, {"status": "unsafe", "why": ['with "Q" at its lowest (0), x']}
WORSE = {"status": "unsafe", "why": ["one", "two"]}


def run(replies, checks, **request):
    """replies: what the model writes each time (or raises). Returns (response, model calls)."""
    with patch.object(generate, "generate_faust", side_effect=replies) as model, \
         patch.object(generate, "validate_faust", return_value=(True, "")), \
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
    assert error_classes.classify_error(text) == error_classes.UNCLASSIFIED
    with patch.object(generate, "_call_api", return_value="") as api:
        generate.generate_faust("a filter", text, provider="anthropic", kind="effect")
    assert "Fix your previous output. It compiles, but" in api.call_args.args[0]
    assert "compiler error" not in api.call_args.args[0]


@pytest.mark.parametrize("second, checks, plays, status", [
    ("b", [BAD, BAD], "a", "unsafe"),                 # no better: keep the first
    ("b", [WORSE, BAD], "b", "unsafe"),               # better, though not whole
    (providers.RateLimited("busy"), [BAD], "a", "unsafe"),
    (providers.BudgetExhausted("late"), [BAD], "a", "unsafe"),
    (providers.OutputTruncated("long"), [BAD], "a", "unsafe"),
    (RuntimeError("no network"), [BAD], "a", "unsafe"),
])
def test_one_repair_and_then_the_user_gets_a_patch(second, checks, plays, status):
    response, model = run(["a", second], checks)
    assert response["success"] and response["reason"] == "ok"
    assert (response["faust_code"], response["knob_check"]["status"], response["attempts"]) == (plays, status, 2)
    assert model.call_count == 2


def test_a_repair_that_does_not_compile_is_dropped():
    with patch.object(generate, "generate_faust", side_effect=["a", "b"]) as model, \
         patch.object(generate, "validate_faust", side_effect=[(True, ""), (False, "syntax error")]), \
         patch.object(knob_ends, "check", side_effect=[BAD]):
        response = generate.generate_json({"prompt": "a filter", "provider": "anthropic"})
    assert (response["faust_code"], response["success"], model.call_count) == ("a", True, 2)


def test_no_attempt_left_means_no_repair():
    response, model = run(["a"], [BAD], max_retries=1)
    assert (response["faust_code"], response["knob_check"], model.call_count) == ("a", BAD, 1)
