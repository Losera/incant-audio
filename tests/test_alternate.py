"""The `alternate` action (ADR-049 step 3): who may see the prompt, and what the oracle says."""
import json
import os
import shutil
import subprocess
import sys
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
    monkeypatch.setenv("GOOGLE_API_KEY", "k")


class TestWhoMaySeeThePrompt:
    def test_a_cloud_patch_is_paired_with_the_local_model(self):
        assert alternate.second_provider("groq") == "ollama"

    def test_a_local_prompt_never_reaches_a_cloud_vendor_by_default(self):
        """Choosing the local model can be a privacy choice."""
        with pytest.raises(alternate.NoSecondModel):
            alternate.second_provider("ollama")

    def test_a_second_cloud_vendor_needs_the_opt_in(self, monkeypatch):
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", "gemini")
        assert alternate.second_provider("groq") == "gemini"

    @pytest.mark.parametrize("value", ["off", "groq"])
    def test_off_or_the_same_provider_means_no_second_patch(self, monkeypatch, value):
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", value)
        with pytest.raises(alternate.NoSecondModel):
            alternate.second_provider("groq")

    def test_a_paid_second_provider_is_refused(self, monkeypatch):
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", "anthropic")
        monkeypatch.setenv("ANTHROPIC_API_KEY", "k")
        response = generate.process_json_request(
            {"action": "alternate", "prompt": "x", "provider": "groq", "faust_code": GAIN})
        assert response["success"] is False and "PLUGINFORGE_ALLOW_PAID" in response["error"]

    def test_a_missing_key_is_reported_not_called(self, monkeypatch):
        monkeypatch.delenv("GOOGLE_API_KEY")
        monkeypatch.setenv("PLUGINFORGE_SECOND_PROVIDER", "gemini")
        with pytest.raises(alternate.NoSecondModel, match="GOOGLE_API_KEY"):
            alternate.second_provider("groq")


class TestResponse:
    def _run(self, monkeypatch, first="safe", second="safe", ok=True):
        seen = {}

        def fake_generate(request):
            seen.update(request)
            return ({"success": True, "faust_code": "SECOND", "reason": "ok"} if ok
                    else {"success": False, "faust_code": None, "reason": "timeout"})

        monkeypatch.setattr(alternate, "check_render", lambda code: {
            "status": second if code == "SECOND" else first, "why": []})
        response = alternate.generate_alternate(
            {"action": "alternate", "prompt": "x", "provider": "groq", "faust_code": GAIN,
             "model": "first-model", "kind": "effect"}, fake_generate)
        return response, seen

    @pytest.mark.parametrize("first,second,prefer", [
        ("unsafe", "safe", "second"), ("safe", "unsafe", "first"),
        ("safe", "safe", None), ("unsafe", "unsafe", None),
        ("unchecked", "safe", None), ("unsafe", "unchecked", None)])
    def test_it_prefers_a_patch_only_on_evidence(self, monkeypatch, first, second, prefer):
        response, _ = self._run(monkeypatch, first, second)
        assert response["prefer"] == prefer
        assert response["checks"]["first"]["status"] == first
        assert response["checks"]["second"]["status"] == second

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


class TestRenderCheck:
    def test_a_missing_oracle_is_unchecked(self, monkeypatch):
        monkeypatch.setitem(sys.modules, "render_oracle", None)
        assert alternate.check_render(GAIN)["status"] == "unchecked"

    @pytest.mark.skipif(shutil.which("faust2sndfile") is None, reason="needs faust2sndfile")
    @pytest.mark.parametrize("code,status", [
        (GAIN, "safe"), (SILENT, "unsafe"),
        ('import("stdfaust.lib"); process = os.osc(440);', "unchecked"),
        ("process = ;", "unchecked")])
    def test_against_the_real_oracle(self, code, status):
        pytest.importorskip("scipy")
        assert alternate.check_render(code)["status"] == status


def test_the_host_gets_one_line_naming_the_reason(monkeypatch):
    """Through the real subprocess: a prompt written for the local model stays local."""
    request = {"action": "alternate", "prompt": "x", "provider": "ollama", "faust_code": GAIN}
    done = subprocess.run([sys.executable, str(ROOT / "llm" / "generate.py"), "--json"],
                          input=json.dumps(request), capture_output=True, text=True, timeout=60,
                          env={**os.environ, "PLUGINFORGE_PROVIDER": "ollama"})
    lines = done.stdout.splitlines()
    assert done.returncode == 0 and len(lines) == 1, done.stderr
    assert json.loads(lines[0])["reason"] == "no_second_model"
