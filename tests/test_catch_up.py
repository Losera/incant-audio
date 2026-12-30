"""tools/catch_up.py: the map of the app covers the code, and the report covers the merges."""
import json
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import catch_up  # noqa: E402

LAST = catch_up.PARTS[-1][0]


def off_the_map(paths):
    return [p for p in paths if p.startswith(catch_up.PRODUCT_DIRS)
            and not p.endswith("CONTRACT.md") and catch_up.part_of(p) == LAST]


def test_every_product_file_is_on_the_map():
    files = subprocess.run(["git", "ls-files", *catch_up.PRODUCT_DIRS], cwd=ROOT, check=True,
                           capture_output=True, text=True).stdout.split()
    assert len(files) > 40
    assert off_the_map(files) == [], "Add these to a part in tools/catch_up.py, or add a part."


def test_a_new_file_nobody_placed_is_caught():
    assert off_the_map(["host/Source/Reverb.cpp"]) == ["host/Source/Reverb.cpp"]


def test_every_pattern_and_proof_still_exists():
    files = subprocess.run(["git", "ls-files"], cwd=ROOT, check=True,
                           capture_output=True, text=True).stdout.splitlines()
    for name, _, globs, proof in catch_up.PARTS:
        for g in globs:
            assert any(catch_up.fnmatch.fnmatchcase(f, g) for f in files), (name, g)
        assert not proof or (ROOT / proof).exists(), proof


@pytest.fixture
def repo(tmp_path, monkeypatch):
    def git(*args):
        return subprocess.run(
            ["git", "-c", "user.name=t", "-c", "user.email=t@example.invalid",
             "-c", "commit.gpgsign=false", *args],
            cwd=tmp_path, check=True, capture_output=True, text=True).stdout.strip()

    def commit(path, title):
        f = tmp_path / path
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text(title)
        git("add", path)
        git("commit", "-q", "-m", title)

    git("init", "-q", "-b", "main")
    commit("README.md", "First")
    monkeypatch.setattr(catch_up, "ROOT", tmp_path)
    monkeypatch.setattr(catch_up, "MARK", tmp_path / "mark.json")
    return git, commit


def test_a_merge_is_listed_by_its_pull_request_title(repo):
    git, commit = repo
    git("checkout", "-q", "-b", "side")
    commit("host/Source/ParamPool.cpp", "wip one")
    commit("host/Source/ParamPool.cpp", "wip two")
    git("checkout", "-q", "main")
    git("merge", "-q", "--no-ff", "side", "-m", "Merge pull request #7 from o/side\n\nKeep every knob")
    out = catch_up.report()
    assert "**Knobs** (1)" in out and "Keep every knob (#7)" in out
    assert "wip" not in out


def test_only_what_came_after_the_mark_is_shown(repo, capsys):
    _, commit = repo
    commit("llm/generate.py", "Old change")
    assert catch_up.main(["--mark"]) == 0
    assert "0 change(s) merged since your last catch-up" in catch_up.report()
    commit("host/Source/FaustEngine.cpp", "New change")
    out = catch_up.report()
    assert "1 change(s)" in out and "New change" in out and "Old change" not in out


@pytest.mark.parametrize("mark", ["not json", "[]", "{}", json.dumps({"head": "f" * 40, "date": "x"})])
def test_a_bad_mark_falls_back_and_says_so(repo, mark):
    _, commit = repo
    commit("llm/generate.py", "A change")
    catch_up.MARK.write_text(mark)
    out = catch_up.report()
    assert "can't be used" in out and "A change" in out


def test_no_git_is_loud(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(catch_up, "ROOT", tmp_path)
    monkeypatch.setattr(catch_up, "MARK", tmp_path / "mark.json")
    assert catch_up.main([]) == 1
    assert "UNKNOWN" in capsys.readouterr().out


def test_the_digest_prints_it():
    body = (ROOT / "tools" / "status_digest.sh").read_text()
    assert "\npython3 tools/catch_up.py" in body
