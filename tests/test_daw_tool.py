"""tools/daw_test.py needs Ardour, so what is checked here is what can go wrong without it:
reading its files and messages, and never calling "couldn't run" a pass.

NOT COVERED: the journey itself. Only running the tool does that.
"""
import math
import os
import struct
import subprocess
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import daw_test  # noqa: E402


@pytest.mark.parametrize("args", [(1, 2, 0.25), ("Common/Quit",), ("abcd", 7), ()])
def test_a_message_survives_the_round_trip(args):
    assert daw_test.read_osc(daw_test.osc("/strip/x", *args)) == ("/strip/x", list(args))


def _wav(path, samples, *, kind=3):
    data = struct.pack(f"<{len(samples)}f", *samples)
    chunks = (b"fmt " + struct.pack("<IHHIIHH", 16, kind, 2, 48000, 384000, 8, 32)
              + b"odd " + struct.pack("<I", 3) + b"abc\0"  # an odd chunk is padded
              + b"data" + struct.pack("<I", len(data)) + data)
    path.write_bytes(b"RIFF" + struct.pack("<I", len(chunks) + 4) + b"WAVE" + chunks)
    return path


def test_loudness_is_the_rms_of_the_last_second(tmp_path):
    quiet = [0.9] * 4800  # before the last second, so it mustn't count
    tone = [0.5 * math.sin(2 * math.pi * 440 * (i // 2) / 48000) for i in range(96000)]
    assert daw_test.loudness(_wav(tmp_path / "a.wav", quiet + tone)) == pytest.approx(
        0.5 / math.sqrt(2), abs=1e-4)


def test_an_empty_or_unreadable_export_is_not_silence(tmp_path):
    with pytest.raises(daw_test.CannotTest):
        daw_test.loudness(_wav(tmp_path / "short.wav", [0.0] * 24))
    with pytest.raises(daw_test.CannotTest):
        daw_test.loudness(_wav(tmp_path / "int.wav", [0.0] * 96000, kind=1))


def test_a_session_file_it_does_not_know_stops_the_test():
    with pytest.raises(daw_test.CannotTest):
        daw_test.prepare_project("<Session></Session>", first=True)


def test_without_ardour_it_says_what_is_missing_and_does_not_pass(tmp_path):
    (tmp_path / "bundle.vst3").mkdir()
    r = subprocess.run([sys.executable, str(ROOT / "tools" / "daw_test.py"),
                        "--vst3", str(tmp_path / "bundle.vst3")],
                       env={"PATH": str(tmp_path)}, text=True, capture_output=True, timeout=30)
    assert r.returncode == 2, r.stdout + r.stderr
    assert "COULD NOT TEST" in r.stdout and "ardour8" in r.stdout and "PASSED" not in r.stdout


def test_no_key_or_setting_of_yours_reaches_the_daw(tmp_path, monkeypatch):
    """It can't spend quota: the plugin gets the stand-in, and nothing to call a model with."""
    monkeypatch.setattr(daw_test, "find_tools", dict)
    for name in ("GROQ_API_KEY", "ANTHROPIC_API_KEY", "PLUGINFORGE_ALLOW_PAID"):
        monkeypatch.setenv(name, "secret")
    daw = daw_test.Daw(tmp_path, tmp_path / "x.vst3")
    daw.control.close()
    assert "secret" not in daw.env.values()
    assert daw.env["PLUGINFORGE_LLM_SCRIPT"] == str(tmp_path / "model.py")
    assert daw.env["HOME"] != os.environ.get("HOME")


def test_a_mistake_in_the_test_does_not_blame_the_plugin(tmp_path, monkeypatch, capsys):
    monkeypatch.setattr(daw_test, "find_tools", dict)
    monkeypatch.setattr(daw_test, "journey", lambda *_: {}["oops"])
    (tmp_path / "x.vst3").mkdir()
    args = ["--vst3", str(tmp_path / "x.vst3"), "--keep", str(tmp_path / "kept")]
    assert daw_test.main(args) == 2
    assert "COULD NOT TEST" in capsys.readouterr().out
    assert daw_test.main(args) == 2, "the folder exists by now"


@pytest.fixture
def daw(tmp_path, monkeypatch):
    monkeypatch.setattr(daw_test, "find_tools", lambda: {"ardour8-export": "export"})
    d = daw_test.Daw(tmp_path, tmp_path / "x.vst3")
    yield d
    d.control.close()


def _exports(daw, monkeypatch, *results):
    """Each export prints a text and finishes, or doesn't. Returns the list it still has to do."""
    left = list(results)

    def run(*_cmd, seconds):
        out, finished = left.pop(0)
        if finished:
            _wav(daw.work / "export.wav", [0.5] * 96000)
        return out, finished

    monkeypatch.setattr(daw, "_run", run)
    return left


def test_ardours_own_stall_is_retried_out_loud(daw, monkeypatch, capsys):
    _exports(daw, monkeypatch, ("* Writing", False), ("* Done", True))
    assert daw.export() == pytest.approx(0.5)
    assert "tried again" in capsys.readouterr().out


def test_an_export_that_always_stalls_is_a_failure(daw, monkeypatch):
    _exports(daw, monkeypatch, *[("* Writing", False)] * 3)
    with pytest.raises(daw_test.PluginFailed):
        daw.export()


def test_a_freeze_once_sound_is_being_written_is_never_retried(daw, monkeypatch):
    left = _exports(daw, monkeypatch, ("* Exporting Audio 40%", False), ("* Done", True))
    with pytest.raises(daw_test.PluginFailed):
        daw.export()
    assert len(left) == 1


def test_nothing_runs_it_automatically():
    """The owner's rule: sparingly, by hand."""
    for f in [ROOT / "tools" / "check.sh", *(ROOT / ".github" / "workflows").glob("*.yml")]:
        assert "daw_test.py" not in f.read_text(), f"{f.name} runs the DAW test"
