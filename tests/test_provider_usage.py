"""What each request really cost, as the provider reported it (llm/providers.py USAGE)."""
import json
import sys
from types import ModuleType, SimpleNamespace

import pytest

import generate
import providers


@pytest.fixture(autouse=True)
def fresh_usage(monkeypatch):
    monkeypatch.setattr(providers, "USAGE", [])


def _openai(monkeypatch, usage, finish="stop"):
    body = {"choices": [{"message": {"content": "process = _;"}, "finish_reason": finish}]}
    if usage is not None:
        body["usage"] = usage
    monkeypatch.setattr(providers, "_post_with_backoff", lambda *a, **k: body)
    return providers.make_generator("groq", system_prompt="s")


def test_openai_compatible_usage_is_recorded_with_cached_tokens(monkeypatch):
    _openai(monkeypatch, {"prompt_tokens": 3500, "completion_tokens": 200,
                          "prompt_tokens_details": {"cached_tokens": 3328},
                          "completion_tokens_details": {"reasoning_tokens": 90}})("x")
    assert providers.USAGE == [{"provider": "groq", "model": "openai/gpt-oss-120b",
                                "prompt_tokens": 3500, "cached_tokens": 3328,
                                "output_tokens": 200, "reasoning_tokens": 90}]


@pytest.mark.parametrize("usage", [None, {}, [], "n/a",
                                   {"prompt_tokens": "3500", "prompt_tokens_details": 7}])
def test_a_count_the_provider_omits_is_unknown_not_zero(monkeypatch, usage):
    assert _openai(monkeypatch, usage)("x") == "process = _;"
    (row,) = providers.USAGE
    assert [v for k, v in row.items() if k.endswith("_tokens")] == [None] * 4


def test_a_truncated_answer_still_counts(monkeypatch):
    """It was paid for, and a retry that hides it makes the total look small."""
    with pytest.raises(providers.OutputTruncated):
        _openai(monkeypatch, {"prompt_tokens": 1, "completion_tokens": 4096}, "length")("x")
    assert providers.USAGE[0]["output_tokens"] == 4096


def test_anthropic_usage_is_recorded(monkeypatch):
    reply = SimpleNamespace(
        stop_reason="end_turn", content=[SimpleNamespace(text="process = _;")],
        usage=SimpleNamespace(input_tokens=10, output_tokens=5, cache_read_input_tokens=8))
    monkeypatch.setattr(providers, "anthropic_client", lambda: SimpleNamespace(
        messages=SimpleNamespace(create=lambda **k: reply)))
    providers.make_generator("anthropic", system_prompt="s")("x")
    assert providers.USAGE[0] == {"provider": "anthropic", "model": "claude-opus-4-8",
                                  "prompt_tokens": 10, "cached_tokens": 8,
                                  "output_tokens": 5, "reasoning_tokens": None}


def test_gemini_usage_is_recorded(monkeypatch):
    reply = SimpleNamespace(text="process = _;", candidates=[], usage_metadata=SimpleNamespace(
        prompt_token_count=20, cached_content_token_count=None,
        candidates_token_count=6, thoughts_token_count=4))
    genai, types = ModuleType("google.genai"), ModuleType("google.genai.types")
    genai.Client = lambda **k: SimpleNamespace(
        models=SimpleNamespace(generate_content=lambda **kw: reply))
    types.GenerateContentConfig = lambda **k: k
    genai.types = types
    google = ModuleType("google")
    google.genai = genai
    for name, module in (("google", google), ("google.genai", genai),
                         ("google.genai.types", types)):
        monkeypatch.setitem(sys.modules, name, module)
    providers.make_generator("gemini", system_prompt="s")("x")
    row = providers.USAGE[0]
    assert (row["prompt_tokens"], row["cached_tokens"], row["output_tokens"],
            row["reasoning_tokens"]) == (20, None, 6, 4)


def test_usage_reaches_the_prompt_log(monkeypatch, tmp_path):
    log = tmp_path / "prompts.jsonl"
    monkeypatch.setenv("PLUGINFORGE_PROMPT_LOG", str(log))
    gen = _openai(monkeypatch, {"prompt_tokens": 7, "completion_tokens": 3})
    gen("first try")
    gen("second try")
    generate.log_user_prompt({"prompt": "x"}, {"success": True, "reason": "ok"})
    assert [u["prompt_tokens"] for u in json.loads(log.read_text())["usage"]] == [7, 7]
