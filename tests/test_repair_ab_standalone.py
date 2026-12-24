"""repair_ab_standalone.py follows the free-only rule (issue #148, ADR-012).

It used to send requests to any hosted model it was given. These tests drive its
real main() with a stand-in where the request is sent: no network, no quota, no
faust and no faust-rs.
"""
import json
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "bench"))
sys.path.insert(0, str(ROOT / "bench" / "repair_ab_repro"))
sys.path.insert(0, str(ROOT / "llm"))

import providers  # noqa: E402
import repair_ab_standalone as standalone  # noqa: E402

CORPUS = ROOT / "bench" / "corpora" / "repair_corpus_20260830.json"
GROQ = "https://api.groq.com/openai/v1"
OPENROUTER = "https://openrouter.ai/api/v1"


@pytest.fixture
def drive(monkeypatch, tmp_path):
    """Runs main() on one program, arm A. Returns (exit code, URLs requested)."""
    monkeypatch.delenv("PLUGINFORGE_ALLOW_PAID", raising=False)
    sent = []

    def stand_in(url, payload, headers, timeout, **kwargs):
        sent.append(url)
        return {"message": {"content": "process = _;"},
                "choices": [{"message": {"content": "process = _;"}}]}

    monkeypatch.setattr(standalone, "_http_post_json", stand_in)
    monkeypatch.setattr(standalone, "validate_faust", lambda code: (True, ""))
    out = tmp_path / "run.json"

    def go(backend, endpoint, model):
        monkeypatch.setattr(sys, "argv", [
            "repair_ab_standalone.py", "--corpus", str(CORPUS), "--arms", "A",
            "--limit", "1", "--backend", backend, "--endpoint", endpoint,
            "--model", model, "--out", str(out)])
        code = standalone.main()
        if code == 0:
            assert len(json.loads(out.read_text())) == 1
        else:
            assert not out.exists()
        return code, sent

    return go


PAID = [
    ("openai", "https://api.openai.com/v1", "gpt-5"),
    ("openai", OPENROUTER, "deepseek/deepseek-chat-v3-0324"),       # no ":free"
    ("openai", "https://api.groq.com.example.com/openai/v1", "m"),  # not Groq
    ("openai", "https://localhost@api.example.com/v1", "m"),        # not this machine
    ("openai", "http://host.docker.internal.example.com/v1", "m"),  # not the host
    ("openai", "http://api.groq.com/openai/v1", "m"),               # not https
    ("openai", "http://[::1", "m"),                                 # not a URL
    ("ollama", "https://ollama.example.com", "qwen2.5-coder:3b"),
]


@pytest.mark.parametrize("backend, endpoint, model", PAID)
def test_a_paid_model_is_refused_before_the_first_request(
        drive, capsys, backend, endpoint, model):
    code, sent = drive(backend, endpoint, model)
    assert code != 0
    assert sent == []
    message = capsys.readouterr().err.strip()
    assert len(message.splitlines()) == 1, message
    assert "PLUGINFORGE_ALLOW_PAID=1" in message


@pytest.mark.parametrize("backend, endpoint, model", PAID)
def test_a_paid_model_runs_when_allowed(drive, monkeypatch, backend, endpoint, model):
    monkeypatch.setenv("PLUGINFORGE_ALLOW_PAID", "1")
    code, sent = drive(backend, endpoint, model)
    assert code == 0
    assert len(sent) == 1


def test_only_the_value_1_allows_a_paid_model(drive, monkeypatch):
    """The same reading of the variable as providers.assert_free."""
    monkeypatch.setenv("PLUGINFORGE_ALLOW_PAID", "0")
    assert drive(*PAID[0]) == (2, [])


@pytest.mark.parametrize("backend, endpoint, model", [
    ("ollama", "http://localhost:11434", "qwen2.5-coder:3b"),
    ("ollama", "http://127.0.0.1:11434", "qwen2.5-coder:3b"),
    ("openai", "http://[::1]:8080/v1", "any-model"),
    ("ollama", "http://host.docker.internal:11434", "qwen2.5-coder:3b"),
    ("openai", GROQ, "llama-3.3-70b-versatile"),       # the example in --help
    ("openai", GROQ + "/", "llama-3.3-70b-versatile"),
    ("openai", OPENROUTER, "deepseek/deepseek-chat-v3-0324:free"),
])
def test_a_local_or_free_model_runs(drive, backend, endpoint, model):
    code, sent = drive(backend, endpoint, model)
    assert code == 0
    assert len(sent) == 1


def test_the_free_list_matches_the_provider_registry():
    """The script can't import llm/providers.py: that needs httpx, and the repro
    image doesn't have the file. So its free list is a copy, and this pins it."""
    registry = {
        spec.base_url: spec.free_model_suffix
        for spec in providers.PROVIDERS.values()
        if spec.free and spec.base_url and spec.prompt_use != "local"}
    assert standalone.FREE_HOSTED == registry
    assert standalone.LOCAL_HOSTS == (*providers._LOCAL_HOSTS, "host.docker.internal")
