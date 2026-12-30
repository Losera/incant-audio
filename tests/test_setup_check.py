"""A broken setup is named, with one thing to do, before a model is called."""
import errno
import io
import json
import socket
import subprocess
from unittest.mock import Mock, patch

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
    monkeypatch.setattr(setup_check, "subprocess", Mock(TimeoutExpired=subprocess.TimeoutExpired))
    setup_check.subprocess.run.return_value.returncode = 0


@pytest.mark.parametrize("action", ["generate", "recommend", "alternate"])
def test_no_faust_costs_no_model_call(monkeypatch, capsys, action):
    monkeypatch.setattr(setup_check.shutil, "which", lambda name: None)
    response, calls = answer(capsys, {"prompt": "a gain", "provider": "ollama", "action": action})
    assert (response["success"], response["fix"], calls) == (False, setup_check.NO_FAUST, 0)


def test_a_faust_that_does_not_start_costs_no_model_call(capsys, faust):
    setup_check.subprocess.run.return_value.returncode = 127
    response, calls = answer(capsys)
    assert (response["fix"], calls) == (setup_check.BAD_FAUST, 0)
    setup_check.subprocess.run.side_effect = subprocess.TimeoutExpired("faust", 10)
    setup_check.check()   # slow is not broken


def test_a_full_disk_costs_no_model_call(monkeypatch, capsys, faust):
    monkeypatch.setattr(setup_check.tempfile, "TemporaryFile", lambda: open("/dev/full", "wb"))
    response, calls = answer(capsys)
    assert (response["success"], response["fix"], calls) == (False, setup_check.DISK_FULL, 0)


def test_an_almost_full_disk_is_full(monkeypatch, tmp_path, faust):
    """A disk with room for a few bytes takes those and says nothing, unless asked again."""
    class AlmostFull(open("/dev/null", "wb", buffering=0).__class__):
        room = 4096

        def write(self, data):
            if not self.room:
                raise OSError(errno.ENOSPC, "No space left on device")
            taken, self.room = min(len(data), self.room), 0
            return taken
    monkeypatch.setattr(setup_check.tempfile, "TemporaryFile", lambda buffering=-1: (
        AlmostFull("/dev/null", "wb") if buffering == 0 else io.BufferedWriter(AlmostFull("/dev/null", "wb"))))
    with pytest.raises(setup_check.SetupProblem, match="disk is full"):
        setup_check.check()


@pytest.mark.parametrize("free, says", [(0, "disk is full"), (10**9, "Can't write to the temporary folder")])
def test_no_usable_temporary_folder(monkeypatch, faust, free, says):
    monkeypatch.setattr(setup_check.tempfile, "TemporaryFile",
                        Mock(side_effect=FileNotFoundError(errno.ENOENT, "No usable temporary directory")))
    monkeypatch.setattr(setup_check.shutil, "disk_usage", lambda _: Mock(free=free))
    with pytest.raises(setup_check.SetupProblem, match=says):
        setup_check.check()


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
    (RuntimeError("HTTP 403: flagged by moderation"), "openrouter", None),
    (RuntimeError("403 PERMISSION_DENIED. Your API key was reported as leaked."), "gemini", "GOOGLE_API_KEY was refused"),
    (RuntimeError("API_KEY_INVALID"), "gemini", "GOOGLE_API_KEY was refused"),
    (ModuleNotFoundError("No module named 'google'"), "gemini", "Run install.sh again"),
    (socket.gaierror(-2, "Name or service not known"), "gemini", "Can't reach gemini"),
    (TimeoutError("timed out"), "gemini", None),
    (providers.RateLimited("HTTP 429"), "groq", None)])
def test_only_a_setup_problem_gets_a_fix(error, provider, says):
    fix = setup_check.what_to_do(error, provider)
    assert fix is None if says is None else says in fix


def test_a_good_setup_changes_nothing(capsys, faust):
    with patch.object(generate, "validate_faust", return_value=(True, "")):
        response, calls = answer(capsys)
    assert response["success"] and "fix" not in response and calls == 1


def test_the_real_sdks_errors_are_recognised():
    anthropic, httpx = pytest.importorskip("anthropic"), pytest.importorskip("httpx")
    with socket.socket() as nobody:   # bound and not listening: a connection is refused
        nobody.bind(("127.0.0.1", 0))
        url = f"http://127.0.0.1:{nobody.getsockname()[1]}"
        client = anthropic.Anthropic(api_key="secret", base_url=url, max_retries=0,
                                     http_client=httpx.Client(trust_env=False))
        with pytest.raises(anthropic.APIConnectionError) as offline:
            client.messages.create(model="x", max_tokens=1, messages=[{"role": "user", "content": "x"}])
        with pytest.raises(httpx.ConnectError) as google:   # what Google's SDK lets through
            httpx.Client(trust_env=False).get(url)
    assert "Can't reach anthropic" in setup_check.what_to_do(offline.value, "anthropic")
    assert "Can't reach gemini" in setup_check.what_to_do(google.value, "gemini")
    request = httpx.Request("POST", url)
    refused = anthropic.AuthenticationError("Error code: 401", response=httpx.Response(401, request=request), body=None)
    fix = setup_check.what_to_do(refused, "anthropic")
    assert "ANTHROPIC_API_KEY was refused" in fix and "secret" not in fix
