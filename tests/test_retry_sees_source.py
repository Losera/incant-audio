"""PF-081: inspect the messages sent by both retry loops, offline."""
from unittest.mock import patch

import pytest

import generate

PROMPT = "a stereo gain effect"
FIRST = "// first draft\nprocess = first_missing;\n"
SECOND = "// second draft\nprocess = second_missing;\n"
GOOD = "process = _, _;"


@pytest.fixture(params=["json", "cli"])
def run_loop(request):
    def run(outputs, validations):
        with patch.object(generate, "_call_api", side_effect=outputs) as api, \
             patch.object(generate, "validate_faust", side_effect=validations):
            if request.param == "json":
                response = generate.generate_json({"prompt": PROMPT, "provider": "gemini"})
                assert response["faust_code"] == GOOD
                assert response["attempts"] == len(outputs)
                assert set(response) == {"success", "faust_code", "attempts", "error",
                                         "reason", "kind", "family", "family_source",
                                         "provider", "model", "knob_check"}
            else:
                assert generate.generate_with_retry(PROMPT, provider="gemini") == GOOD
        return [call.args for call in api.call_args_list]

    return run


def test_only_latest_failed_program_and_error(run_loop):
    initial, retry, last = run_loop(
        [FIRST, SECOND, GOOD], [(False, "error one"), (False, "error two"), (True, "")])
    assert initial[0] == PROMPT
    assert PROMPT in retry[0] and FIRST in retry[0] and "error one" in retry[0]
    assert PROMPT in last[0] and SECOND in last[0] and "error two" in last[0]
    assert FIRST not in last[0] and "error one" not in last[0]


def test_preflight_includes_feedback_and_drops_entire_program(run_loop):
    with patch.object(generate.providers, "preflight_prior_source", return_value=False) as fit:
        _, retry = run_loop([FIRST, GOOD], [(False, "compiler feedback"), (True, "")])
    content, provider, _, _, system = retry
    candidate = fit.call_args.args[1]
    fit.assert_called_once_with(system, candidate, generate.MAX_OUTPUT_TOKENS, "gemini",
                                dense_text=FIRST + "compiler feedback")
    assert provider == "gemini"
    assert FIRST in candidate
    for part in (PROMPT, "compiler feedback"):
        assert part in candidate and part in content
    for line in FIRST.splitlines():
        assert line not in content


def test_truncation_clears_previous_failure(run_loop):
    _, _, last = run_loop(
        [FIRST, generate.providers.OutputTruncated("cut off"), GOOD],
        [(False, "old error"), (True, "")])
    assert last[0] == PROMPT + generate._TRUNCATION_HINT


def test_refine_keeps_original_and_returns_only_raw_error():
    original = "process = _;"
    with patch.object(generate, "_call_api", side_effect=[FIRST, SECOND]) as api, \
         patch.object(generate, "validate_faust", return_value=(False, "raw error")):
        result = generate.generate_json({"prompt": PROMPT, "prior_source": original,
                                         "refine_mode": "surgical", "provider": "gemini",
                                         "max_retries": 2})
    assert original in api.call_args.args[0] and FIRST in api.call_args.args[0]
    assert result == {"success": False, "faust_code": None, "attempts": 2,
                      "error": "raw error", "reason": "invalid_faust"}


def test_a_program_is_priced_as_code_not_prose():
    """Faust runs denser than prose. Priced as prose, this program fits groq's
    ceiling; at its measured density the request would be refused with a 413."""
    providers = generate.providers
    ceiling = providers.request_ceiling(provider="groq")
    size = int(ceiling / providers.DENSE_TOKENS_PER_CHAR) + 1
    program = "x" * size
    assert providers.headroom_tokens(program, provider="groq") > 0
    assert providers.preflight_prior_source("", program, provider="groq")
    assert not providers.preflight_prior_source("", program, provider="groq", dense_text=program)


def test_refine_retry_prices_the_existing_patch_as_code():
    original = "process = _;"
    with patch.object(generate, "_call_api", side_effect=[FIRST, SECOND]), \
         patch.object(generate, "validate_faust", return_value=(False, "raw error")), \
         patch.object(generate.providers, "preflight_prior_source", return_value=True) as fit:
        generate.generate_json({"prompt": PROMPT, "prior_source": original,
                                "refine_mode": "surgical", "provider": "gemini",
                                "max_retries": 2})
    assert fit.call_args.kwargs["dense_text"] == original + FIRST + "raw error"


def test_dense_rate_covers_recorded_programs():
    # 0.494 tokens/char is the 99th percentile over 2,221 recorded programs (PF-081).
    assert generate.providers.DENSE_TOKENS_PER_CHAR >= 0.494
