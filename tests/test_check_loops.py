"""tools/check_loops.py must go red when a check fails, disappears or can't run."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import check_loops  # noqa: E402


@pytest.fixture
def build(tmp_path, monkeypatch):
    """Stand-ins that print every line the table asks for."""
    monkeypatch.setenv("DISPLAY", ":0")
    monkeypatch.delenv("PF_LD_PRELOAD", raising=False)
    wanted = {}
    for rows in check_loops.LOOPS.values():
        for _, where, line in rows:
            wanted.setdefault(where, []).append(line)
    for name, lines in wanted.items():
        if name == check_loops.PYTHON:
            continue
        program = tmp_path / f"{name}_artefacts" / "Debug" / name
        program.parent.mkdir(parents=True)
        program.write_text("#!/bin/sh\n" + "".join(f"echo '  [ OK ] {line} -- 12 ms'\n" for line in lines))
        program.chmod(0o755)
    monkeypatch.setattr(check_loops, "LOOPS", {
        loop: [row for row in rows if row[1] != check_loops.PYTHON] for loop, rows in check_loops.LOOPS.items()})
    return tmp_path


def swap(build):
    return build / "SwapModelTest_artefacts/Debug/SwapModelTest"


def test_all_there(build, capsys):
    assert check_loops.main([str(build)]) == 0
    said = capsys.readouterr().out
    assert "FAIL" not in said and "step 5" in said, "the known gaps are named every time"


@pytest.mark.parametrize("change", [
    lambda p: p.write_text(p.read_text().replace("[ OK ] the host restarts", "[FAIL] the host restarts")),
    lambda p: p.write_text(p.read_text().replace("the host restarts mid-swap", "renamed")),
    lambda p: p.write_text(p.read_text() + "exit 1\n"),
    lambda p: p.write_text(p.read_text() + "kill -SEGV $$\n"),
    lambda p: p.unlink(),
])
def test_a_check_that_fails_vanishes_or_crashes(build, capsys, change):
    change(swap(build))
    assert check_loops.main([str(build)]) == 1
    assert "FAILED" in capsys.readouterr().out


def test_the_python_rows(monkeypatch, tmp_path):
    good, bad, empty = (tmp_path / f"test_{n}.py" for n in ("good", "bad", "empty"))
    good.write_text("def test_a(): pass\n")
    bad.write_text("def test_a(): pass\ndef test_b(): assert 0\n")
    empty.write_text("import pytest\n@pytest.mark.skip\ndef test_a(): pass\n")
    monkeypatch.setattr(check_loops, "ROOT", tmp_path)
    monkeypatch.setattr(check_loops, "LOOPS", {"Make": [("x", check_loops.PYTHON, f.name) for f in (good, bad, empty)]})
    ok, passed, _ = check_loops.run(check_loops.PYTHON, tmp_path)
    assert not ok and passed == {"test_good.py"}
