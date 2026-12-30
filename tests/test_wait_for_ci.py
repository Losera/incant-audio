"""A release waits for CI: tools/wait_for_ci.sh, and release.yml's use of it."""
import json
import os
import re
import shutil
import subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent


def run(tmp_path, *answers, minutes=0):
    """Each answer is what GitHub says at one look: [(name, conclusion[, app])], or None for an error."""
    for i, answer in enumerate(answers):
        body = "" if answer is None else json.dumps({"check_runs": [
            {"id": n, "name": c[0], "conclusion": c[1], "app": {"slug": c[2] if len(c) > 2 else "github-actions"}}
            for n, c in enumerate(answer)]})
        (tmp_path / f"{i}.json").write_text(body)
    gh = tmp_path / "gh"
    gh.write_text(f"""#!/bin/bash
n=$(cat {tmp_path}/n 2>/dev/null || echo 0); echo $((n + 1)) > {tmp_path}/n
[ -s {tmp_path}/$n.json ] || exit 1
jq -r "${{@: -1}}" {tmp_path}/$n.json
""")
    gh.chmod(0o755)
    done = subprocess.run([ROOT / "tools/wait_for_ci.sh", "abc", str(minutes)], capture_output=True, text=True,
                          timeout=30, env={**os.environ, "PATH": f"{tmp_path}:{os.environ['PATH']}",
                                           "GH_REPO": "o/r", "WAIT_SECONDS": "0"})
    return done.returncode, done.stdout


GREEN = [("test", "success"), ("build-host", "success")]
needs_jq = pytest.mark.skipif(shutil.which("jq") is None, reason="jq stands in for gh's --jq")


@needs_jq
@pytest.mark.parametrize("answers, code, says", [
    ([GREEN], 0, "green"),
    ([[("test", "success"), ("build-host", None)], None, GREEN], 0, "green"),
    ([[("test", "success"), ("build-host", "failure")]], 1, "build-host ended as failure"),
    ([[("test", "cancelled"), ("build-host", None)]], 1, "test ended as cancelled"),
    ([[("test", "success"), ("build-host", "skipped")]], 1, "skipped"),
    ([[("test", "success")]] * 4, 1, "Still missing: build-host"),
    ([[]] * 4, 1, "tag a commit that is on main"),
    ([[("build-host", "failure"), *GREEN]], 0, "green"),                            # run again, now green
    ([[*GREEN, ("build-host", "failure")]], 1, "failure"),                          # and the other way
    ([[("test", "success"), ("build-host", "success", "someone")]] * 4, 1, "Still missing: build-host"),
])
def test_it_waits_for_both_jobs(tmp_path, answers, code, says):
    result, said = run(tmp_path, *answers, minutes=3)
    assert result == code and says in said, said


def test_the_jobs_it_waits_for_exist_and_a_tag_cannot_skip_it():
    tests, release = ((ROOT / ".github/workflows" / name).read_text() for name in ("test.yml", "release.yml"))
    assert re.search(r"^  test:$", tests, re.M) and re.search(r"^  build-host:$", tests, re.M)
    gate, package = release.split("\n  linux-package:\n")
    assert "run: tools/wait_for_ci.sh" in gate
    head = package.split("steps:")[0]
    assert "needs: green-ci\n" in head and "needs.green-ci.result == 'success' ||" in head
    assert "gh release create" in package and "gh release create" not in gate
