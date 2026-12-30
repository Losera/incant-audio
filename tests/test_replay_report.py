"""tools/replay_report.sh keeps a stranger's patch in a sandbox and names a crash.

The replay itself is tested in host/tests/OfflineRenderTest.cpp (checkReportReplay). Here a
small stand-in takes its place, so these need bubblewrap and no build.
"""
import os
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "tools" / "replay_report.sh"


def replay(tmp_path, body, **env):
    report = tmp_path / "problem 1.json"
    report.write_text("the report")
    stand_in = tmp_path / "stand_in"
    stand_in.write_text(f"#!/bin/bash\n{body}\n")
    stand_in.chmod(0o755)
    return subprocess.run([SCRIPT, report], capture_output=True, text=True, timeout=60,
                          env={**os.environ, "PLUGINFORGE_REPLAY_BIN": str(stand_in), **env})


def test_it_refuses_without_a_sandbox(tmp_path):
    tools = tmp_path / "bin"
    tools.mkdir()
    for name in ("bash", "env", "dirname", "realpath", "timeout", "mktemp", "tee", "grep", "tail", "cut", "rm"):
        (tools / name).symlink_to(shutil.which(name))
    done = replay(tmp_path, "echo ran", PATH=str(tools))
    assert done.returncode == 2 and "bubblewrap" in done.stderr and "ran" not in done.stdout


needs_bwrap = pytest.mark.skipif(
    not os.environ.get("GITHUB_ACTIONS")   # CI installs it, so there a sandbox that can't start fails
    and (shutil.which("bwrap") is None
         or subprocess.run(["bwrap", "--unshare-all", "--ro-bind", "/", "/", "true"], capture_output=True).returncode != 0),
    reason="bubblewrap can't start here")


@needs_bwrap
def test_the_sandbox_hides_keys_files_and_the_network(tmp_path):
    done = replay(tmp_path, f"""
        cat "$2"; echo
        echo "key=[$GROQ_API_KEY]"
        [ -e {ROOT}/llm ] && echo "sees the repo"
        [ -e {Path.home()}/.bashrc ] && echo "sees home"
        touch /usr/x 2>/dev/null && echo "writes the system"
        [ "$(ls /sys/class/net 2>/dev/null; tail -n +3 /proc/net/dev | cut -d: -f1 | tr -d ' ')" = lo ] && echo "no network"
        exit 0""", GROQ_API_KEY="secret")
    assert done.returncode == 0, done.stderr
    assert done.stdout.split("\n")[:3] == ["the report", "key=[]", "no network"]


@needs_bwrap
@pytest.mark.parametrize("body, code, says", [
    ("exit 0", 0, ""), ("exit 1", 1, ""), 
    ("echo '  trying: one'; echo '  trying: two'; kill -FPE $$", 3, "crashed (exit 136) while: two"),
    ("sleep 30", 3, "never finished. It hung while: starting")])
def test_the_exit_code_says_what_happened(tmp_path, body, code, says):
    done = replay(tmp_path, body, PLUGINFORGE_REPLAY_TIMEOUT="2")
    assert done.returncode == code and says in done.stdout, done.stdout + done.stderr
