"""A broken setup is named, with one thing to do, before a model is called."""
import errno
import json
from unittest.mock import patch

import pytest

import generate
import providers
import setup_check


def answer(capsys, request=None, **replaced):
    """What the plugin gets, and how often the model was called."""
    with patch.object(generate, "_call_api", return_value="process = _;", **replaced) as model:
        generate._run_subprocess_mode(lambda: request or {"prompt": "a gain", "provider": "ollama"})
    return json.loads(capsys.readouterr().out.strip()), model.call_count


@pytest.fixture(autouse=True)
def _quiet(monkeypatch, tmp_path):
    monkeypatch.setenv("PLUGINFORGE_PROMPT_LOG", "0")


@pytest.fixture
def faust(monkeypatch):
    monkeypatch.setattr(setup_check.shutil, "which", lambda name: f"/usr/bin/{name}")


@pytest.mark.parametrize("action", ["generate", "recommend", "alternate"])
def test_no_faust_costs_no_model_call(monkeypatch, capsys, action):
    monkeypatch.setattr(setup_check.shutil, "which", lambda name: None)
    response, calls = answer(capsys, {"prompt": "a gain", "provider": "ollama", "action": action})
    assert (response["success"], response["fix"], calls) == (False, setup_check.NO_FAUST, 0)


def test_a_full_disk_costs_no_model_call(monkeypatch, capsys, faust):
    monkeypatch.setattr(setup_check.tempfile, "TemporaryFile", lambda **_: open("/dev/full", "wb", buffering=0))
    response, calls = answer(capsys)
    assert (response["success"], response["fix"], calls) == (False, setup_check.DISK_FULL, 0)


@pytest.mark.parametrize("error, fix", [
    (OSError(errno.ENOSPC, "No space left on device"), setup_check.DISK_FULL),
    (FileNotFoundError(errno.ENOENT, "No such file", "faust"), setup_check.NO_FAUST)])
def test_the_model_is_not_asked_to_repair_the_computer(capsys, faust, error, fix):
    with patch.object(generate.subprocess, "run", side_effect=error):
        response, calls = answer(capsys)
    assert (response["fix"], calls) == (fix, 1)


@pytest.mark.parametrize("error, provider, says", [
    (RuntimeError("Request to https://x failed \u2014 HTTP 401: bad key"), "groq", "GROQ_API_KEY was refused. Check it in /"),
    (RuntimeError("400 INVALID_ARGUMENT. API key not valid."), "gemini", "GOOGLE_API_KEY was refused"),
    (RuntimeError("HTTP 401: no"), None, "The API key was refused"),
    (providers.ProviderUnavailable("provider transport remained unavailable"), "ollama", "Ollama isn't answering"),
    (providers.ProviderUnavailable("provider transport remained unavailable"), "groq", "Can't reach groq"),
    (providers.ProviderUnavailable("provider remained unavailable \u2014 HTTP 503"), "groq", None),
    (RuntimeError("HTTP 400: bad request"), "groq", None),
    (providers.RateLimited("HTTP 429"), "groq", None)])
def test_only_a_setup_problem_gets_a_fix(error, provider, says):
    fix = setup_check.what_to_do(error, provider)
    assert fix is None if says is None else says in fix


def test_a_good_setup_changes_nothing(capsys, faust):
    with patch.object(generate, "validate_faust", return_value=(True, "")):
        response, calls = answer(capsys)
    assert response["success"] and "fix" not in response and calls == 1
