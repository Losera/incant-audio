"""A release waits for CI: tools/wait_for_ci.sh, and release.yml's use of it."""
import json
import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent


def run(tmp_path, *looks, minutes=0):
    """Each look is what GitHub says: (status, {job: conclusion}), None for no run, or "down"."""
    for i, look in enumerate(looks):
        status, jobs = look if isinstance(look, tuple) else ("", {})
        (tmp_path / f"{i}.runs").write_text("" if look == "down" else json.dumps(
            {"workflow_runs": [{"id": 7, "status": status}] if look else []}))
        (tmp_path / f"{i}.jobs").write_text("" if jobs == "down" else json.dumps(
            {"jobs": [{"name": n, "conclusion": c} for n, c in dict(jobs if jobs != "down" else {}).items()]}))
    gh = tmp_path / "gh"
    gh.write_text(f"""#!/bin/bash
echo "$2" >> {tmp_path}/asked
n=$(grep -c workflows {tmp_path}/asked); f={tmp_path}/$((n - 1)).jobs
[[ "$2" == */workflows/* ]] && f={tmp_path}/$((n - 1)).runs
[ -s "$f" ] || exit 1
jq -r "${{@: -1}}" "$f"
""")
    gh.chmod(0o755)
    done = subprocess.run([ROOT / "tools/wait_for_ci.sh", "abc", str(minutes)], capture_output=True, text=True,
                          timeout=30, env={**os.environ, "PATH": f"{tmp_path}:{os.environ['PATH']}",
                                           "GH_REPO": "o/r", "WAIT_SECONDS": "0"})
    return done.returncode, done.stdout


GREEN = ("completed", {"test": "success", "build-host": "success"})
needs_jq = pytest.mark.skipif(shutil.which("jq") is None, reason="jq stands in for gh's --jq")


@needs_jq
@pytest.mark.parametrize("looks, code, says", [
    ([GREEN], 0, "CI is green"),
    ([None, ("in_progress", {}), "down", ("completed", "down"), GREEN], 0, "CI is green"),
    ([("completed", {"test": "success", "build-host": "failure"})], 1, "build-host ended as failure"),
    ([("completed", {"test": "cancelled", "build-host": "success"})], 1, "test ended as cancelled"),
    ([("completed", {"test": "success", "build-host": "skipped"})], 1, "build-host ended as skipped"),
    ([("completed", {"test": "success", "build-host-2": "success"})], 1, "build-host ended as missing"),
    ([None] * 5, 1, "has to be a commit that was pushed to main"),
    ([("in_progress", {"test": "success", "build-host": "success"})] * 5, 1, "No finished CI run"),
])
def test_it_waits_for_both_jobs(tmp_path, looks, code, says):
    result, said = run(tmp_path, *looks, minutes=4)
    assert result == code and says in said, said


@needs_jq
def test_only_a_push_to_main_counts(tmp_path):
    run(tmp_path, GREEN)
    asked = (tmp_path / "asked").read_text()
    assert "head_sha=abc&event=push&branch=main" in asked


def test_the_jobs_it_waits_for_exist_and_a_tag_cannot_skip_it():
    tests, release = ((ROOT / ".github/workflows" / name).read_text() for name in ("test.yml", "release.yml"))
    assert re.search(r"^  test:$", tests, re.M) and re.search(r"^  build-host:$", tests, re.M)
    gate, package = release.split("\n  linux-package:\n")
    assert "run: tools/wait_for_ci.sh" in gate
    head = package.split("steps:")[0]
    assert "needs: green-ci\n" in head and "needs.green-ci.result == 'success' ||" in head
    assert "gh release create" in package and "gh release create" not in gate
