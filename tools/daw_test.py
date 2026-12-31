#!/usr/bin/env python3
"""Use the built plugin in a real DAW (Ardour), start to finish, without a person or a screen.

    python3 tools/daw_test.py                      the build in host/build
    python3 tools/daw_test.py --vst3 PATH          another build
    python3 tools/daw_test.py --keep DIR           keep the screenshots and logs there

WHEN TO RUN IT. By hand, and sparingly: before a release, or after a change to saving, the
plugin window or the patch swap. It is deliberately not in tools/check.sh and not in CI.

IT COSTS NOTHING. A stand-in script answers instead of the model, and Ardour gets a clean
environment with no API keys in it, so it can't spend quota. It uses its own hidden display and
its own home folder: your desktop, your Ardour settings and your projects aren't touched.

WHAT IT DOES
  1. Loads the plugin on a test tone and checks that the tone passes through unchanged.
  2. Types a prompt, generates, and checks the patch and its knob arrive.
  3. Turns the knob from the DAW.
  4. Closes the window while a patch is generating, reopens it, and looks for the patch.
  5. Saves, quits, reopens the project, and checks the patch and the knob came back.
  6. Exports the project without a window and measures the sound against the knob.
  7. Quits while a patch that never finishes compiling is stuck, and checks nothing is left.

EXIT CODES. 0: all passed. 1: the plugin failed a check. 2: the test itself couldn't run, which
says nothing about the plugin. Never read 2 as a pass.

WHAT IT DOES NOT COVER. Whether anything sounds good. REAPER or any other DAW. A real model. The
synth plugin. The look of the window: it reads the state file the editor writes, not the pixels.
Two clicks go to fixed places (the prompt box, and the plugin's name in Ardour's mixer strip), so
moving either gives exit code 2, not 1.

NEEDS: Ardour 8 (made with 8.4), Xvfb, openbox, xdotool, dbus-run-session, and ImageMagick's
`import` for the screenshots.
"""
from __future__ import annotations

import argparse
import array
import json
import math
import os
import re
import shutil
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
import traceback
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
PLUGIN = "PluginForge Host"
RATE = 48000
TONE_PEAK = 0.25
SECONDS = 2
ARDOUR_TICKS = 282240000  # Ardour 8's own clock ticks per second, in a session file


class PluginFailed(Exception):
    """The plugin did something wrong."""


class CannotTest(Exception):
    """The test couldn't get far enough to say anything about the plugin."""


# ------------------------------------------------------------------ small formats


def osc(path: str, *args) -> bytes:
    """One Open Sound Control message, which is how Ardour is told what to do."""
    def pad(b: bytes) -> bytes:
        return b + b"\0" * (4 - len(b) % 4)

    tags, body = ",", b""
    for a in args:
        if isinstance(a, int):
            tags, body = tags + "i", body + struct.pack(">i", a)
        elif isinstance(a, float):
            tags, body = tags + "f", body + struct.pack(">f", a)
        else:
            tags, body = tags + "s", body + pad(str(a).encode())
    return pad(path.encode()) + pad(tags.encode()) + body


def read_osc(message: bytes) -> tuple[str, list]:
    """The address and arguments of a message that Ardour sent back."""
    def text(at: int) -> tuple[str, int]:
        raw = message[at:message.index(b"\0", at)]
        return raw.decode(errors="replace"), at + (len(raw) // 4 + 1) * 4

    path, at = text(0)
    tags, at = text(at)
    args = []
    for tag in tags[1:]:
        if tag == "s":
            value, at = text(at)
        elif tag in "if":
            value, at = struct.unpack(">" + tag, message[at:at + 4])[0], at + 4
        else:  # 8 bytes each: h (integer) and d (float)
            value, at = struct.unpack(">" + tag.replace("h", "q"), message[at:at + 8])[0], at + 8
        args.append(value)
    return path, args


def loudness(wav: Path) -> float:
    """RMS of the last second of a 32-bit float WAV. (Python's `wave` can't read those.)"""
    data, pos = wav.read_bytes(), 12
    fmt = None
    while pos + 8 <= len(data):
        kind, size = data[pos:pos + 4], struct.unpack("<I", data[pos + 4:pos + 8])[0]
        chunk = data[pos + 8:pos + 8 + size]
        if kind == b"fmt ":
            fmt = struct.unpack("<HHI", chunk[:8])
        elif kind == b"data":
            if fmt is None or fmt[0] != 3:
                raise CannotTest(f"the export isn't 32-bit float: {fmt}")
            floats = array.array("f", chunk[:len(chunk) // 4 * 4])[-RATE * fmt[1]:]
            if len(floats) < RATE * fmt[1]:
                raise CannotTest("the export is shorter than one second")
            return math.sqrt(sum(x * x for x in floats) / len(floats))
        pos += 8 + size + (size & 1)
    raise CannotTest("the export has no sound data")


# ------------------------------------------------------------------ files the test writes

TONE_LUA = """ardour { ["type"] = "dsp", name = "Incant Test Tone", category = "Test",
  license = "MIT", author = "Incant", description = "440 Hz" }
function dsp_ioconfig () return { { audio_in = -1, audio_out = -1 } } end
local rate, n = 48000, 0
function dsp_init (r) rate = r end
function dsp_run (ins, outs, count)
  local t = {}
  for i = 1, count do
    t[i] = %s * math.sin (2 * math.pi * 440 * n / rate); n = (n + 1) %% rate
  end
  for c = 1, #outs do outs[c]:set_table (t, count) end
end
""" % TONE_PEAK

PROJECT_LUA = """AudioEngine:set_backend("None (Dummy)", "", "")
local s = assert(create_session(arg[1], "t", %d), "no session")
local tone = ARDOUR.LuaAPI.new_luaproc(s, "Incant Test Tone")
assert(not tone:isnil(), "no test tone")
local p = ARDOUR.LuaAPI.new_plugin(s, "%s", ARDOUR.PluginType.VST3, "")
assert(not p:isnil(), "Ardour can't load the plugin")
assert(s:master_out():add_processor_by_index(tone, 0, nil, true) == 0)
assert(s:master_out():add_processor_by_index(p, 1, nil, true) == 0)
s:save_state("")
close_session()
print("PROJECT MADE")
""" % (RATE, PLUGIN)

CONFIG = """<?xml version="1.0" encoding="UTF-8"?>
<Ardour>
  <Config>
    <Option name="osc-port" value="%d"/>
    <Option name="try-autostart-engine" value="1"/>
    <Option name="use-osc" value="1"/>
    <Option name="hide-dummy-backend" value="0"/>
  </Config>
  <Extra><AudioMIDISetup><EngineStates>
    <State backend="None (Dummy)" driver="Normal Speed" device="Silence" input-device=""
      output-device="" sample-rate="48000" buffer-size="1024" n-periods="0" input-latency="0"
      output-latency="0" lm-input="" lm-output="" active="1" use-buffered-io="0"
      midi-option="1 in, 1 out, Silence" lru="1"><MIDIDevices/></State>
  </EngineStates></AudioMIDISetup></Extra>
</Ardour>
"""

# A closed plugin window is destroyed, not hidden: the harder case, and what many DAWs do.
UI_CONFIG = """<?xml version="1.0" encoding="UTF-8"?>
<Ardour><UI>
  <Option name="hide-splash-screen" value="1"/>
  <Option name="check-announcements" value="0"/>
  <Option name="plugin-gui-behavior" value="PluginGUIDestroyAny"/>
</UI></Ardour>
"""

# Answers in place of llm/generate.py. `next.json` holds what to send back, and how slowly.
MODEL = """import json, os, sys, time
here = os.path.dirname(os.path.abspath(__file__))
request = json.load(open(sys.argv[sys.argv.index("--request-file") + 1]))
with open(os.path.join(here, "requests.log"), "a") as f:
    f.write(json.dumps(request) + "\\n")
if request.get("action", "generate") != "generate":
    print(json.dumps({"success": False, "error": "not part of this test"}))
    sys.exit()
answer = json.load(open(os.path.join(here, "next.json")))
time.sleep(answer["wait"])
print(json.dumps({"success": True, "provider": "stand-in", "model": "stand-in",
                  "faust_code": answer["code"]}))
"""


def gain_patch(level: float) -> str:
    return f'level = hslider("Level",{level},0,1,0.01);\nprocess = *(level), *(level);\n'


STUCK_PATCH = """import("stdfaust.lib");
process = par(i,4000,os.osc(i+1)) :> _ : seq(i,300,fi.lowpass(3,1000+i));
"""


def prepare_project(text: str, *, first: bool) -> str:
    """Edit a session file so that Ardour opens it on its own, with the plugin window up."""
    text = re.sub(r"\n\s*<EngineHints[^>]*/>", "", text)  # else it asks about the device
    text = text.replace('"Open Sound Control (OSC)" active="0"',
                        '"Open Sound Control (OSC)" active="1"')
    if not re.search(r'<Protocol [^>]*"Open Sound Control \(OSC\)"[^>]* active="1"', text):
        raise CannotTest("this Ardour has no OSC support")
    if first:
        end = f'end="a{SECONDS * ARDOUR_TICKS}"'
        text = text.replace("<Locations/>", '<Locations><Location id="90001" name="session" '
                            f'start="a0" {end} flags="IsSessionRange" locked="0"/></Locations>')
        route = re.search(r'<Route [^>]*?\bid="(\d+)" name="Master"', text)
        plugin = re.search(rf'<Processor id="(\d+)" name="{PLUGIN}"', text)
        if not route or not plugin or "IsSessionRange" not in text:
            raise CannotTest("the session file isn't laid out as expected; is this Ardour 8?")
        text = text.replace(
            "</Session>", f'<Extra><UI><Window name="P-{route[1]}-{plugin[1]}" visible="1" '
            'x-off="100" y-off="100" x-size="900" y-size="540" custom-ui="1"/></UI></Extra>\n'
            "</Session>")
    return text


# ------------------------------------------------------------------ the machine


def find_tools() -> dict[str, str]:
    """Every program the test needs, or CannotTest naming all that are missing."""
    found, missing = {}, []
    for name in ("Xvfb", "openbox", "xdotool", "dbus-run-session", "import", "ardour8-lua",
                 "ardour8-export"):
        found[name] = shutil.which(name) or ""
        if not found[name]:
            missing.append(name)
    found["ardour"] = shutil.which("ardour8") or shutil.which("ardour") or ""
    if not found["ardour"]:
        missing.append("ardour8")
    libs = Path(os.environ.get("INCANT_ARDOUR_LIB", "/usr/lib/ardour8"))
    found["scanner"] = str(libs / "ardour-vst3-scanner")
    if not Path(found["scanner"]).exists():
        missing.append(found["scanner"])
    found["libs"] = str(libs)
    if missing:
        raise CannotTest("not installed: " + ", ".join(missing))
    return found


def newest_build() -> Path:
    builds = sorted((ROOT / "host" / "build").glob(
        f"PluginForgeHost_artefacts/*/VST3/{PLUGIN}.vst3"), key=lambda p: p.stat().st_mtime)
    if not builds:
        raise CannotTest("no built plugin in host/build. Build PluginForgeHost_VST3, or use --vst3")
    return builds[-1]


def wait_for(what, seconds: float, step: float = 0.2):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        got = what()
        if got:
            return got
        time.sleep(step)
    return None


class Daw:
    def __init__(self, work: Path, vst3: Path):
        self.work, self.tools = work, find_tools()
        self.home = work / "home"
        self.state_file = work / "state.json"
        self.project = work / "t"  # Ardour wants the folder and the session to share a name
        self.session = self.project / "t.ardour"
        self.display = self.ardour = None
        self.background: list[subprocess.Popen] = []
        self.shots = 0

        for d in (".vst3", ".config/ardour8/scripts"):
            (self.home / d).mkdir(parents=True)
        (self.home / ".vst3" / vst3.name).symlink_to(vst3.resolve())
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        self.control = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.control.bind(("127.0.0.1", 0))
        config = self.home / ".config" / "ardour8"
        (config / "config").write_text(CONFIG % self.port)
        (config / "ui_config").write_text(UI_CONFIG)
        (config / ".a8").write_text("")  # else it opens the first-run guide
        (config / "scripts" / "tone.lua").write_text(TONE_LUA)
        (work / "model.py").write_text(MODEL)
        (work / "requests.log").write_text("")

        # Built from nothing, so no API key or PLUGINFORGE_* setting of yours can get in.
        self.env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"), "LANG": "C.UTF-8",
            "HOME": str(self.home), "XDG_CONFIG_HOME": str(self.home / ".config"),
            "XDG_DATA_HOME": str(self.home / ".local/share"),
            "XDG_CACHE_HOME": str(self.home / ".cache"),
            "PLUGINFORGE_LLM_SCRIPT": str(work / "model.py"),
            "PLUGINFORGE_PYTHON": sys.executable,
            "PLUGINFORGE_COCKPIT_STATE": str(self.state_file),
        }

    # -- without a window

    def _run(self, *cmd: str, seconds: float = 40) -> tuple[str, bool]:
        """What the command printed, and whether it finished in time."""
        env = {**self.env, "LD_LIBRARY_PATH": self.tools["libs"]}
        name, log = Path(cmd[0]).name, self.work / "last-command.log"
        with open(log, "wb") as f:
            p = subprocess.Popen(cmd, env=env, stdout=f, stderr=f, start_new_session=True)
            try:
                code = p.wait(seconds)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)  # some of these are scripts with children
                p.wait()
                code = None
        out = log.read_text(errors="replace")
        with open(self.work / "headless.log", "a") as f:
            f.write(f"$ {' '.join(cmd)}\n{out}\n{'KILLED: too slow' if code is None else ''}\n")
        # A crash is a signal here, or 128 and up when a wrapper script reports it.
        if code is not None and (code < 0 or code > 128):
            raise PluginFailed(f"{name} crashed with the plugin loaded (exit {code})")
        return out, code is not None

    def make_project(self) -> None:
        bundle = self.home / ".vst3" / f"{PLUGIN}.vst3"
        # Ardour ignores a scan made in the same second as the plugin's own files.
        newest = max((p.stat().st_mtime for p in bundle.resolve().rglob("*")), default=0)
        time.sleep(min(2.0, max(0.0, newest + 2 - time.time())))
        out, _ = self._run(self.tools["scanner"], "-f", str(bundle))
        if "Found Plugin" not in out:
            raise PluginFailed("Ardour's scanner doesn't accept the plugin (see headless.log)")
        script = self.work / "project.lua"
        script.write_text(PROJECT_LUA)
        out, finished = self._run(self.tools["ardour8-lua"], str(script), str(self.project))
        if not finished:
            raise PluginFailed("loading the plugin without a window never finished")
        if "Ardour can't load the plugin" in out:
            raise PluginFailed("Ardour's scanner accepts the plugin, but it doesn't load")
        if "PROJECT MADE" not in out:
            raise CannotTest("couldn't make the project (see headless.log)")
        self.session.write_text(prepare_project(self.session.read_text(), first=True))

    def export(self) -> float:
        wav = self.work / "export.wav"
        for attempt in range(1, 4):
            wav.unlink(missing_ok=True)
            out, finished = self._run(self.tools["ardour8-export"], "-b", "float", "-o", str(wav),
                                      str(self.project), "t", seconds=15)
            if finished:
                break
            # Ardour 8.4 stalls here in about one export in ten, with or without the plugin
            # (seen 2026-12-31 on a project with only the test tone). Never retried silently, and
            # not at all once sound is being written: that would be the plugin.
            if attempt == 3 or "Exporting Audio" in out:
                raise PluginFailed(f"the export froze (attempt {attempt}; see headless.log)")
            print("  note  Ardour's export stalled before it began, so it's tried again. Ardour "
                  "does this without the plugin too.", flush=True)
        if not wav.exists():
            raise CannotTest("Ardour exported nothing (see headless.log)")
        return loudness(wav)

    # -- with a window

    def start_display(self) -> None:
        for _ in range(5):  # two tests starting together can be given the same number
            r, w = os.pipe()
            self.display = subprocess.Popen(
                [self.tools["Xvfb"], "-displayfd", str(w), "-screen", "0", "1600x1000x24"],
                pass_fds=(w,), stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            os.close(w)
            number = os.read(r, 16).decode().strip()
            os.close(r)
            self.env["DISPLAY"] = f":{number}"
            time.sleep(0.5)
            if number and self.display.poll() is None and self.x("getdisplaygeometry"):
                break
            self.display.kill()
            self.display.wait()
        else:
            raise CannotTest("the hidden display didn't start")
        self.background = [self.display, subprocess.Popen(
            [self.tools["openbox"]], env=self.env, stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL)]

    def open(self) -> None:
        self.session.write_text(prepare_project(self.session.read_text(), first=False))
        self.state_file.unlink(missing_ok=True)
        log = open(self.work / "ardour.log", "a")
        self.ardour = subprocess.Popen(
            [self.tools["dbus-run-session"], self.tools["ardour"], str(self.project)],
            env=self.env, stdout=log, stderr=log, start_new_session=True)
        log.close()
        self.need(self.window, 30, "Ardour didn't open the project with the plugin's window")
        self.need(self.state, 15, "the plugin's window opened but doesn't report its state")
        time.sleep(1)  # the window is there before it takes clicks

    def alive(self) -> None:
        if self.display.poll() is not None:
            raise CannotTest("the hidden display went away")
        if self.ardour is not None and self.ardour.poll() is not None:
            raise PluginFailed(f"Ardour died (exit {self.ardour.returncode}; see ardour.log)")

    def need(self, what, seconds: float, message: str):
        """Something the test needs. Missing is CannotTest, unless Ardour has died."""
        def look():
            self.alive()
            return what()
        got = wait_for(look, seconds)
        if not got:
            raise CannotTest(message)
        return got

    def expect(self, what, seconds: float, message: str):
        """Something the plugin has to do. Missing is a failure of the plugin."""
        def look():
            self.alive()
            return what()
        got = wait_for(look, seconds)
        if not got:
            raise PluginFailed(f"{message}. It says: {self.state()}")
        return got

    def x(self, *args: str) -> str:
        return subprocess.run([self.tools["xdotool"], *args], env=self.env, text=True,
                              capture_output=True, timeout=15).stdout.strip()

    def window(self) -> str:
        return self.x("search", "--onlyvisible", "--name", f"{PLUGIN}.*VST3").split("\n")[0]

    def state(self) -> dict | None:
        """What the open plugin window shows, as the editor itself writes it ten times a second."""
        try:
            if time.time() - self.state_file.stat().st_mtime > 2:
                return None  # no window is writing it
            return json.loads(self.state_file.read_text())
        except (OSError, ValueError):
            return None  # not there yet, or caught half-written

    def knob(self) -> float | None:
        s = self.state()
        if not s or not s["status"].startswith("Ready"):
            return None
        return next((c["value"] for c in s["controls"] if c["label"] == "Level"), None)

    def knob_is(self, value: float):
        return lambda: (k := self.knob()) is not None and abs(k - value) < 0.005

    def tell(self, path: str, *args) -> None:
        # Always from the same socket: Ardour keeps its settings per sender.
        self.control.sendto(osc(path, *args), ("127.0.0.1", self.port))

    def replies(self, seconds: float) -> list[tuple[str, list]]:
        got, end = [], time.monotonic() + seconds
        while (left := end - time.monotonic()) > 0:
            self.control.settimeout(left)
            try:
                got.append(read_osc(self.control.recv(65536)))
            except socket.timeout:
                break
        return got

    def turn_knob(self, value: float) -> None:
        """Set the plugin's first parameter from the DAW, and check that the DAW took it."""
        self.tell("/set_surface", 0, 63, 0, 0, 0, 0, 0)  # 63: every kind of strip, the master too
        self.tell("/strip/list")  # numbers the strips; the master is 1
        self.replies(0.5)
        self.tell("/strip/plugin/parameter", 1, 2, 1, value)  # strip 1, second plugin, first knob
        self.replies(0.3)
        self.tell("/strip/plugin/descriptor", 1, 2)
        # strip, plugin, parameter, its name, ..., its value
        now = next((a[-1] for path, a in self.replies(1.0)
                    if path == "/strip/plugin/descriptor" and a[:3] == [1, 2, 1]), None)
        if now is None or abs(now - value) > 0.005:
            raise CannotTest(f"Ardour didn't take the knob's new value (it says {now})")

    def generate(self, prompt: str, code: str, wait: float) -> None:
        (self.work / "next.json").write_text(json.dumps({"code": code, "wait": wait}))
        window = self.window()
        size = dict(re.findall(r"(\w+)=(\d+)", self.x("getwindowgeometry", "--shell", window)))
        sent = f'"prompt": "{prompt}", "action": "generate"'
        for attempt in range(1, 4):
            self.x("windowactivate", "--sync", window)
            self.x("mousemove", "--window", window, "250", str(int(size["HEIGHT"]) - 55),
                   "click", "--repeat", "3", "1")
            time.sleep(0.3)
            self.x("type", "--delay", "15", prompt)
            self.x("key", "ctrl+Return")
            if wait_for(lambda: sent in (self.work / "requests.log").read_text(), 5):
                return
            self.alive()
            self.screenshot("typing-went-nowhere")
            if attempt < 3:
                # Seen 2026-12-31, only in a window that had just opened on a busy machine.
                print("  note  clicked the prompt box and typed, but the keys went elsewhere. "
                      "Trying again.", flush=True)
        raise CannotTest("typed a prompt three times, but it never reached the generator. "
                         "Has the prompt box moved?")

    def close_window(self) -> None:
        self.x("windowactivate", "--sync", self.window())
        self.x("key", "alt+F4")
        self.need(lambda: not self.window(), 10, "the plugin's window didn't close")
        # Destroyed, not hidden: a hidden one would go on writing its state.
        self.need(lambda: self.state() is None, 10, "the plugin's window was hidden, not closed")

    def reopen_window(self) -> None:
        main = self.x("search", "--onlyvisible", "--name", "t - Ardour$").split("\n")[0]
        if not main:
            raise CannotTest("can't find Ardour's main window")
        self.x("mousemove", "--window", main, "60", "221", "click", "--repeat", "2",
               "--delay", "80", "1")
        self.need(self.window, 15, "double-clicking the plugin's name didn't open its window")
        self.need(self.state, 15, "the reopened window doesn't report its state")

    def save(self) -> None:
        before = self.session.stat().st_mtime_ns
        self.tell("/save_state")
        self.need(lambda: self.session.stat().st_mtime_ns != before, 15, "Ardour didn't save")
        time.sleep(0.5)

    def ours(self) -> list[str]:
        """Processes that Ardour or the plugin started and that are still running."""
        mark, found = f"HOME={self.home}".encode(), []
        background = {p.pid for p in self.background}
        for p in Path("/proc").glob("[0-9]*"):
            try:
                if (int(p.name) not in background
                        and mark in (p / "environ").read_bytes().split(b"\0")
                        and (p / "stat").read_text().rsplit(")", 1)[1].split()[0] != "Z"):
                    cmd = (p / "cmdline").read_bytes().replace(b"\0", b" ").decode(errors="replace")
                    found.append(f"{p.name} {cmd.strip()[:120]}")
            except OSError:
                continue
        return found

    def quit(self, within: float) -> float:
        start = time.monotonic()
        self.tell("/access_action", "Common/Quit")
        if wait_for(lambda: self.ardour.poll() is not None, within) is None:
            raise PluginFailed(f"Ardour was still running {within:.0f} s after it was told to quit")
        took, code = time.monotonic() - start, self.ardour.returncode
        self.ardour = None
        if code != 0:
            raise PluginFailed(f"Ardour crashed while quitting (exit {code}; see ardour.log)")
        if wait_for(lambda: not self.ours(), 5) is None:
            raise PluginFailed(f"left running after the DAW quit: {self.ours()}")
        return took

    def screenshot(self, name: str) -> None:
        if "DISPLAY" in self.env:
            self.shots += 1
            subprocess.run([self.tools["import"], "-window", "root",
                            str(self.work / f"{self.shots:02d}-{name}.png")],
                           env=self.env, capture_output=True, timeout=30)

    def stop(self) -> None:
        for line in self.ours():
            try:
                os.kill(int(line.split()[0]), signal.SIGKILL)
            except OSError:
                pass
        for p in reversed(self.background):
            p.kill()
            p.wait()


# ------------------------------------------------------------------ the journey


def journey(daw: Daw, say) -> None:
    tone = TONE_PEAK / math.sqrt(2)

    def sounds_like(level: float, what: str) -> None:
        got = daw.export() / tone
        if abs(got - level) > 0.01:
            raise PluginFailed(f"{what}: expected {level:.2f} of the tone, got {got:.3f}")

    daw.make_project()
    sounds_like(1.0, "with no patch, the tone should pass through")
    say("loads, and passes sound through untouched")

    daw.start_display()
    daw.open()
    daw.generate("a quiet gain", gain_patch(0.5), wait=1)
    daw.expect(daw.knob_is(0.5), 40, "the generated patch never arrived")
    daw.screenshot("generated")
    say("generates a patch from a typed prompt")

    daw.turn_knob(0.25)
    daw.expect(daw.knob_is(0.25), 10, "the DAW turned the knob and the plugin didn't follow")
    say("follows a knob turned in the DAW")

    daw.generate("a louder gain", gain_patch(0.8), wait=5)
    daw.close_window()
    time.sleep(6)
    daw.reopen_window()
    daw.expect(daw.knob_is(0.8), 40, "the patch made while the window was closed is missing")
    daw.screenshot("reopened-window")
    say("keeps a patch that finished while its window was closed")

    daw.turn_knob(0.6)
    daw.expect(daw.knob_is(0.6), 10, "the DAW turned the knob and the plugin didn't follow")
    daw.save()
    took = daw.quit(within=20)
    say(f"saves, and quits cleanly ({took:.1f} s)")

    daw.open()
    daw.expect(daw.knob_is(0.6), 40, "the reopened project lost its patch or its knob")
    daw.screenshot("reopened-project")
    say("brings the patch and the knob back with the project")

    daw.generate("a patch that never compiles", STUCK_PATCH, wait=0)
    time.sleep(4)
    stuck = daw.state()
    if not stuck or stuck["status"].startswith("Ready"):
        raise CannotTest(f"the patch meant to get stuck didn't: {stuck}")
    daw.save()
    daw.screenshot("stuck")
    took = daw.quit(within=10)
    say(f"quits while a compile is stuck, and leaves nothing running ({took:.1f} s)")

    sounds_like(0.6, "the saved project, exported")
    say("exports the saved project with the right sound")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--vst3", type=Path, help="the built .vst3 bundle to test")
    ap.add_argument("--keep", type=Path, help="keep screenshots and logs in this new folder")
    args = ap.parse_args(argv)

    if args.keep:
        try:
            args.keep.mkdir(parents=True)
        except OSError as e:
            print(f"COULD NOT TEST: --keep needs a new folder: {e}")
            return 2
    work = (args.keep or Path(tempfile.mkdtemp(prefix="incant-daw-"))).resolve()
    daw, code, start = None, 0, time.monotonic()
    try:
        vst3 = args.vst3 or newest_build()
        if not vst3.is_dir():
            raise CannotTest(f"no plugin at {vst3}")
        print(f"testing {vst3}", flush=True)
        daw = Daw(work, vst3)
        journey(daw, lambda line: print(f"  ok    {line}", flush=True))
        print(f"PASSED in {time.monotonic() - start:.0f} s. Nobody has listened to it.")
    except PluginFailed as e:
        print(f"  FAIL  {e}")
        code = 1
    except (CannotTest, subprocess.TimeoutExpired, OSError) as e:
        print(f"COULD NOT TEST: {e}\nThis says nothing about the plugin. It is not a pass.")
        code = 2
    except Exception:  # a mistake in this file must not read as a failure of the plugin
        traceback.print_exc()
        print("COULD NOT TEST: the error above is in the test itself.")
        code = 2
    finally:
        if daw:
            if code:
                daw.screenshot("at-the-end")
            daw.stop()
        if code or args.keep:
            print(f"screenshots and logs: {work}")
        else:
            shutil.rmtree(work, ignore_errors=True)
    return code


if __name__ == "__main__":
    sys.exit(main())
