"""Every command that calls a model refuses a paid one unless PLUGINFORGE_ALLOW_PAID=1.

Each runs as a user would run it, with a paid OpenRouter model and every key removed. The
network is unreachable, so a check that is gone shows up as a different failure.
"""
import os
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
JUDGE = (
    "import sys; sys.path[:0] = ['bench', 'llm']; import score_efficacy as s; "
    "s.JUDGE_PROVIDER, s.JUDGE_MODEL = 'openrouter', {model!r}; s.run_judge([], {{}})"
)


def _run(*args: str, **env: str) -> subprocess.CompletedProcess:
    base = {k: v for k, v in os.environ.items()
            if not k.endswith("_API_KEY") and k.lower() not in ("no_proxy", "all_proxy")}
    # Both spellings: a client may read either, and the lowercase one wins in some.
    dead = {name: "http://127.0.0.1:9" for name in
            ("HTTPS_PROXY", "HTTP_PROXY", "https_proxy", "http_proxy")}
    return subprocess.run(
        [sys.executable, *args], cwd=ROOT, text=True, capture_output=True, timeout=60,
        env=base | dead | {"PLUGINFORGE_ALLOW_PAID": "0", "OPENROUTER_API_KEY": "not-a-key"} | env)


@pytest.mark.parametrize("args, env", [
    (["llm/generate.py", "a delay"],
     {"PLUGINFORGE_PROVIDER": "openrouter", "PLUGINFORGE_MODEL": "vendor/paid"}),
    (["bench/run_efficacy_study.py", "--provider", "openrouter", "--model", "vendor/paid",
      "--dry-run"], {}),
    (["bench/check_layered_voice_generalization.py", "--provider", "openrouter",
      "--model", "vendor/paid", "--dry-run"], {}),
    (["-c", JUDGE.format(model="vendor/paid")], {}),
])
def test_a_paid_model_is_refused(args, env):
    out = _run(*args, **env)
    assert out.returncode != 0
    assert "vendor/paid" in out.stderr and "a paid model" in out.stderr, out.stderr[-800:]


def test_a_free_judge_is_not_blocked_by_the_default_model():
    out = _run("-c", JUDGE.format(model="vendor/x:free"), PLUGINFORGE_MODEL="vendor/paid")
    assert out.returncode == 0, out.stderr[-800:]
