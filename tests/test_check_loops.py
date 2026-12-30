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
        for _, where, *lines in rows:
            wanted.setdefault(where, []).extend(lines)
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
    assert "FAIL" not in said and "PF-084" in said, "the known gaps are named every time"


@pytest.mark.parametrize("change", [
    lambda p: p.write_text(p.read_text().replace("[ OK ] the host restarts", "[FAIL] the host restarts")),
    lambda p: p.write_text(p.read_text().replace("the host restarts mid-swap", "renamed")),
    lambda p: p.write_text(p.read_text() + "exit 1\n"),
    lambda p: p.write_text(p.read_text() + "kill -SEGV $$\n"),
    lambda p: p.unlink(),
    # One that passed doesn't make up for one that failed under the same name.
    lambda p: p.write_text(p.read_text() + "echo '  [FAIL] the host restarts mid-swap -- again'\n"),
])
def test_a_check_that_fails_vanishes_or_crashes(build, capsys, change):
    change(swap(build))
    assert check_loops.main([str(build)]) == 1
    assert "FAILED" in capsys.readouterr().out


def test_what_failed_is_named_even_in_a_long_log(build, capsys):
    swap(build).write_text("#!/bin/sh\necho '  [FAIL] the broken one'\nseq 2000\nexit 1\n")
    assert check_loops.main([str(build)]) == 1
    assert "[FAIL] the broken one" in capsys.readouterr().out


def test_the_python_rows(monkeypatch, tmp_path):
    (tmp_path / "test_x.py").write_text('''
import pytest
def test_good(): pass
@pytest.mark.skip
def test_skipped(): pass
@pytest.mark.parametrize("n", ["a b", "c"])
def test_one_of_two(n): assert n == "c"
class TestC:
    @pytest.mark.parametrize("n", ["a b", "c"])
    def test_both(self, n): pass
''')
    names = ["test_x.py::" + n for n in ("test_good", "test_skipped", "test_one_of_two", "TestC::test_both")]
    monkeypatch.setattr(check_loops, "ROOT", tmp_path)
    monkeypatch.setattr(check_loops, "LOOPS", {"Make": [("x", check_loops.PYTHON, n) for n in names]})
    ok, checks, _ = check_loops.run(check_loops.PYTHON, tmp_path)
    assert not ok
    assert [check_loops.is_covered(n, check_loops.PYTHON, checks) for n in names] == [True, False, False, True]
