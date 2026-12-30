"""The `alternate` action (ADR-049 step 3): who may see the prompt, and what the oracle says."""
import json
import os
import shutil
import signal
import subprocess
import sys
import time
from pathlib import Path

import pytest

import alternate
import generate
import providers

ROOT = Path(__file__).resolve().parent.parent
GAIN = 'import("stdfaust.lib");\nprocess = *(hslider("Gain", 0.5, 0, 1, 0.01));\n'
SILENT = "process = *(0);\n"


@pytest.fixture(autouse=True)
def clean_env(monkeypatch):
    for name in ("PLUGINFORGE_SECOND_PROVIDER", "PLUGINFORGE_SECOND_MODEL",
                 "PLUGINFORGE_MODEL", "PLUGINFORGE_ALLOW_PAID"):
        monkeypatch.delenv(name, raising=False)
    # Every key is set, so a refusal below can only come from the rule under test.
    for spec in providers.PROVIDERS.values():
        if spec.env_var:
            monkeypatch.setenv(spec.env_var, "k")


class TestWhoMaySeeThePrompt:
    def test_a_cloud_patch_is_paired_with_the_local_model(self):
        assert alternate.second_model("groq")[0] == "ollama"

    def test_a_local_prompt_never_reaches_a_cloud_vendor_by_default(self):
        """Choosing the local model can be a privacy choice."""
        with pytest.raises(alternate.NoSecondModel):
            alternate.second_model("ollama")

    def test_a_second_cloud_vendor_needs_the_opt_in(self, monkeypatch):
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", "gemini")
        assert alternate.second_model("groq")[0] == "gemini"

    def test_the_plugins_own_setting_is_an_opt_in_too(self, monkeypatch):
        assert alternate.second_model("groq", "gemini")[0] == "gemini"
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", "ollama")
        assert alternate.second_model("groq", "gemini")[0] == "ollama"

    @pytest.mark.parametrize("env,config", [("gemini", "off"), ("off", "gemini"), ("", "Off")])
    def test_off_in_either_place_is_final(self, monkeypatch, env, config):
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", env)
        with pytest.raises(alternate.NoSecondModel, match="turned off"):
            alternate.second_model("groq", config)

    def test_the_plugins_setting_reaches_the_choice(self):
        response = generate.process_json_request(
            {"action": "alternate", "prompt": "x", "provider": "groq", "faust_code": GAIN,
             "second_provider": "off"})
        assert "turned off" in response["error"]

    @pytest.mark.parametrize("value", ["off", "groq"])
    def test_off_or_the_same_provider_means_no_second_patch(self, monkeypatch, value):
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", value)
        with pytest.raises(alternate.NoSecondModel):
            alternate.second_model("groq")

    def test_a_paid_second_provider_is_refused(self, monkeypatch):
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", "anthropic")
        monkeypatch.setenv("ANTHROPIC_API_KEY", "k")
        response = generate.process_json_request(
            {"action": "alternate", "prompt": "x", "provider": "groq", "faust_code": GAIN})
        assert response["success"] is False and "PLUGINFORGE_ALLOW_PAID" in response["error"]

    def test_a_paid_model_from_a_free_provider_is_refused(self, monkeypatch):
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", "openrouter")
        monkeypatch.setenv("PLUGINFORGE_SECOND_MODEL", "vendor/paid-model")
        with pytest.raises(providers.PaidProviderError, match="paid model"):
            alternate.second_model("groq")
        monkeypatch.setenv("PLUGINFORGE_SECOND_MODEL", "vendor/model:free")
        assert alternate.second_model("groq") == ("openrouter", "vendor/model:free")

    def test_a_missing_key_is_reported_not_called(self, monkeypatch):
        monkeypatch.delenv("GOOGLE_API_KEY")
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", "gemini")
        with pytest.raises(alternate.NoSecondModel, match="GOOGLE_API_KEY"):
            alternate.second_model("groq")


class TestResponse:
    def _run(self, monkeypatch, first="safe", second="safe", ok=True):
        seen = {}

        def fake_generate(request):
            seen.update(request)
            return ({"success": True, "faust_code": "SECOND", "reason": "ok"} if ok
                    else {"success": False, "faust_code": None, "reason": "timeout"})

        def fake_check(code, timeout=None):
            seen[f"timeout for {code}"] = timeout
            return {"status": second if code == "SECOND" else first, "why": ["because"]}

        monkeypatch.setattr(alternate, "check_render", fake_check)
        response = alternate.generate_alternate(
            {"action": "alternate", "prompt": "x", "provider": "groq", "faust_code": GAIN,
             "model": "first-model", "kind": "effect"}, fake_generate)
        return response, seen

    @pytest.mark.parametrize("first,second,prefer", [
        ("unsafe", "safe", "second"), ("safe", "safe", None), ("unchecked", "safe", None),
        ("safe", "unchecked", None), ("unsafe", "unchecked", None)])
    def test_it_prefers_a_patch_only_on_evidence(self, monkeypatch, first, second, prefer):
        response, _ = self._run(monkeypatch, first, second)
        assert response["success"] and response["prefer"] == prefer
        assert response["checks"]["first"]["status"] == first
        assert response["checks"]["second"]["status"] == second

    @pytest.mark.parametrize("first", ["safe", "unsafe", "unchecked"])
    def test_an_unsafe_second_patch_is_never_handed_over(self, monkeypatch, first):
        response, _ = self._run(monkeypatch, first, "unsafe")
        assert response["success"] is False and response["faust_code"] is None
        assert response["reason"] == "unsafe_patch" and response["error"] == "because"
        assert "prefer" not in response

    def test_generation_and_checks_share_one_deadline(self, monkeypatch):
        clock = [0.0]
        monkeypatch.setattr(alternate.time, "monotonic", lambda: clock[0])

        def slow_generate(request):
            assert request["budget"].total == alternate.BUDGET_S < alternate.TOTAL_S < 300
            clock[0] = alternate.TOTAL_S - 5
            return {"success": True, "faust_code": "SECOND", "reason": "ok"}

        timeouts = []
        monkeypatch.setattr(alternate, "check_render", lambda code, timeout=None: (
            timeouts.append(timeout) or {"status": "safe", "why": []}))
        alternate.generate_alternate(
            {"prompt": "x", "provider": "groq", "faust_code": GAIN}, slow_generate)
        assert timeouts == [None, 5]

    def test_the_second_model_is_its_own(self, monkeypatch):
        """PLUGINFORGE_MODEL and the request's model both name the first provider's model."""
        monkeypatch.setenv("PLUGINFORGE_MODEL", "first-model")
        response, seen = self._run(monkeypatch)
        expected = providers.PROVIDERS["ollama"].default_model
        assert (seen["provider"], seen["model"]) == ("ollama", expected)
        assert (response["provider"], response["model"]) == ("ollama", expected)
        assert seen["kind"] == "effect"

    def test_a_failed_second_patch_makes_no_claim_about_the_first(self, monkeypatch):
        response, _ = self._run(monkeypatch, ok=False)
        assert response["action"] == "alternate" and response["reason"] == "timeout"
        assert "prefer" not in response and "checks" not in response

    def test_a_request_without_the_first_patch_is_an_error(self):
        response = generate.process_json_request(
            {"action": "alternate", "prompt": "x", "provider": "groq"})
        assert response["reason"] == "error" and response["action"] == "alternate"

    def test_the_first_provider_must_be_named(self):
        response = generate.process_json_request(
            {"action": "alternate", "prompt": "x", "faust_code": GAIN})
        assert "needs 'provider'" in response["error"]


NAN_ON_SILENCE = ('import("stdfaust.lib"); n(x) = 0.1*x/ba.slidingRMS(1024, x); '
                  "process = n, n;")
LATE_RUNAWAY = "process = par(i, 2, @(24000) : (+ ~ (@(23999) : *(1.5))));"
CRASHES = "process(x) = x + float((int(x*1000) + 7) % int(x*0));"


class TestRenderCheck:
    def test_a_missing_oracle_is_unchecked(self, monkeypatch, tmp_path):
        """The layout of a release archive: llm/ without bench/."""
        shutil.copytree(ROOT / "llm", tmp_path / "llm")
        monkeypatch.setattr(alternate, "_CHECKER", tmp_path / "llm" / "alternate.py")
        result = alternate.check_render(GAIN)
        assert result["status"] == "unchecked" and "render_oracle" in result["why"][0]

    def test_a_stuck_check_ends_with_everything_it_started(self, monkeypatch, tmp_path):
        marker = tmp_path / "survived"
        script = tmp_path / "stuck.py"
        script.write_text(
            "import subprocess, time\n"
            f"subprocess.Popen(['sh', '-c', 'sleep 2; touch {marker}'])\n"
            "time.sleep(60)\n")
        monkeypatch.setattr(alternate, "_CHECKER", script)
        started = time.monotonic()
        result = alternate.check_render(GAIN, timeout=1)
        assert result["status"] == "unchecked" and "longer than" in result["why"][0]
        assert time.monotonic() - started < 2
        time.sleep(1.5)
        assert not marker.exists()

    def test_the_check_ends_when_the_generator_is_killed(self, tmp_path):
        """The host kills only generate.py, when the user moves on or closes the window."""
        pytest.importorskip("scipy")
        began, survived = tmp_path / "began", tmp_path / "survived"
        temp = tmp_path / "temp"
        temp.mkdir()
        for name in ("faust", "faust2sndfile"):   # the check runs one, then the other
            slow = tmp_path / name
            slow.write_text(f"#!/bin/sh\ntouch {began}\nsleep 2\ntouch {survived}\n")
            slow.chmod(0o755)
        parent = subprocess.Popen(
            [sys.executable, "-c", f"import alternate; alternate.check_render({GAIN!r})"],
            cwd=ROOT / "llm", env={**os.environ, "TMPDIR": str(temp),
                                          "PATH": f"{tmp_path}:{os.environ['PATH']}"})
        try:
            deadline = time.monotonic() + 30
            while not began.exists() and time.monotonic() < deadline:
                time.sleep(0.05)
            assert began.exists(), "the check never started"
            assert list(temp.iterdir())
        finally:
            parent.kill()
            parent.wait()
        time.sleep(2.5)
        assert not survived.exists()
        assert not list(temp.iterdir()), "its files are still there"

    def test_the_check_ends_even_when_sh_cannot_start(self, tmp_path):
        ended = subprocess.run(
            [sys.executable, "-c",
             "import alternate, os, time\n"
             "alive, ours = os.pipe()\n"
             "os.close(ours)\n"          # the generator is already gone
             f"alternate.threading.Thread(target=alternate._end_with, args=(alive, {str(tmp_path)!r}), "
             "daemon=True).start()\n"
             "time.sleep(2)\n"
             "print('still running')\n"],
            cwd=ROOT / "llm", env={**os.environ, "PATH": str(tmp_path)},
            start_new_session=True, capture_output=True, text=True, timeout=60)
        assert "still running" not in ended.stdout
        assert ended.returncode == -signal.SIGKILL

    def test_no_time_left_is_unchecked(self):
        assert alternate.check_render(GAIN, timeout=-1)["status"] == "unchecked"

    @pytest.mark.skipif(shutil.which("faust2sndfile") is None, reason="needs faust2sndfile")
    @pytest.mark.parametrize("code,status,why", [
        (GAIN, "safe", ""),
        (SILENT, "unsafe", "silent"),
        (NAN_ON_SILENCE, "unsafe", "NaN"),
        (CRASHES, "unsafe", "crashed"),
        ("process = _ : + ~ _;", "unsafe", ""),
        # Silent while the burst plays, so there is no level to compare the tail with.
        (LATE_RUNAWAY, "unchecked", "decay"),
        ('import("stdfaust.lib"); process = os.osc(440);', "unchecked", "zero-input"),
        ("process = ;", "unchecked", "")])
    def test_against_the_real_oracle(self, code, status, why):
        pytest.importorskip("scipy")
        result = alternate.check_render(code)
        assert result["status"] == status, result
        assert why in " ".join(result["why"])


def test_the_host_gets_one_line_naming_the_reason(tmp_path):
    """Through the real subprocess: a prompt written for the local model stays local."""
    # CI's Python job has no Faust, and that would be the answer instead. Nothing compiles here.
    stand_in = tmp_path / "faust"
    stand_in.write_text("#!/bin/sh\n")
    stand_in.chmod(0o755)
    request = {"action": "alternate", "prompt": "x", "provider": "ollama", "faust_code": GAIN}
    done = subprocess.run([sys.executable, str(ROOT / "llm" / "generate.py"), "--json"],
                          input=json.dumps(request), capture_output=True, text=True, timeout=60,
                          # Empty, not unset: a developer's .env fills in what is unset.
                          env={**os.environ, "PLUGINFORGE_PROVIDER": "ollama",
                               "PATH": f"{tmp_path}{os.pathsep}{os.environ['PATH']}",
                               "PLUGINFORGE_SECOND_PROVIDER": ""})
    lines = done.stdout.splitlines()
    assert done.returncode == 0 and len(lines) == 1, done.stderr
    assert json.loads(lines[0])["reason"] == "no_second_model"


def test_an_unexpected_failure_still_names_its_action(monkeypatch, capsys):
    def boom(request):
        raise RuntimeError("ollama is not running")

    monkeypatch.setattr(generate, "process_json_request", boom)
    generate._run_subprocess_mode(lambda: {"action": "alternate", "provider": "ollama"})
    assert json.loads(capsys.readouterr().out)["action"] == "alternate"
