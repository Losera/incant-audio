"""Plays a patch with each control at both ends, before anyone hears it (PF-085).

A patch can compile and sound fine until one knob reaches its lowest or highest, where the
sound blows up and the output guard mutes it. The compiler can't see that. This plays the
patch the way the plugin does, through libfaust, which the plugin needs anyway. So it adds
no dependency, unlike bench/render_oracle.py, which needs a C++ compiler.

It runs in a process of its own: a patch is a program, and it can crash or never finish.
It says what breaks and nothing about how a patch sounds.
"""
from __future__ import annotations

import ctypes as C
import json
import math
import os
import random
import resource
import signal
import subprocess
import sys
import time
from pathlib import Path
from typing import Any

import voice_contract

PR_SET_DUMPABLE = 4       # linux/prctl.h
TIMEOUT_S = 10.0          # a normal patch takes well under one
RATE, BLOCK, HALF_SECOND = 48000, 512, 47
LISTEN, LONGEST = 4, 20   # half-seconds at each setting: two seconds, then ten if it was getting louder
EXTRA_S = 2.0             # the most time all of that second listening may take
TOO_LOUD = 15.8           # +24 dB over full scale, for an input at 0.25
MAX_CHANNELS = 8

# How generate.py recognises this as a repair that isn't a compile error.
BREAKS = "It compiles, but it breaks when it plays: "

START = "with every control where it starts"
CRASH = "it crashes"
CUT_SHORT = "and the check took too long to finish"


def crashes(found: dict[str, Any]) -> bool:
    return any(why.endswith(CRASH) for why in found["why"])


def is_better(new: dict[str, Any], old: dict[str, Any]) -> bool:
    """Is `new` certainly the better of two patches, when `old` is unsafe? If in doubt, no.

    The number of faults says nothing: a patch that is broken from the start may show one.
    """
    def how_bad(found: dict[str, Any]) -> int:
        return (0 if found["status"] == "safe" else 3 if crashes(found)
                else 2 if any(why.startswith(START) for why in found["why"]) else 1)
    if new.get("silent") and not old.get("silent"):
        return False   # the user would hear nothing until they found the right knob
    return new["status"] != "unchecked" and CUT_SHORT not in new["why"] and how_bad(new) < how_bad(old)


def check(faust_code: str, timeout: float = TIMEOUT_S) -> dict[str, Any]:
    """{"status": "safe" | "unsafe" | "unchecked", "why": [...]}, as alternate.py's checks.

    "unchecked" is neither a pass nor a fail: no libfaust, or it took too long before
    anything was found.
    """
    if timeout <= 0:
        return {"status": "unchecked", "why": ["no time left for the check"]}
    try:
        done = subprocess.run([sys.executable, __file__], input=faust_code, capture_output=True,
                              encoding="utf-8", errors="replace", timeout=min(timeout, TIMEOUT_S))
        out, ended, code = done.stdout, True, done.returncode
    except subprocess.TimeoutExpired as exc:
        out, ended, code = (exc.stdout or b"").decode("utf-8", "replace"), False, 0
    except OSError as exc:
        return {"status": "unchecked", "why": [str(exc)[:300]]}

    # One JSON value a line: where it is, then what it found there. A line cut short by a
    # crash is dropped.
    where, why, finished, skipped = None, [], False, None
    silent: dict[str, Any] = {}   # {"silent": True} if nothing is heard where the controls start
    for line in out.splitlines():
        try:
            said = json.loads(line)
        except ValueError:
            continue
        where = said.get("at", where)
        skipped = said.get("skipped", skipped)
        finished = finished or "end" in said
        silent = {"silent": True} if said.get("silent") else silent
        if "found" in said:
            why.append(f"{where}, {said['found']}")
    if code == -signal.SIGFPE:
        # Integer % by 0. The plugin makes that 0 (PF-101), so nothing is wrong with it. But
        # the controls after this one weren't heard.
        skipped = "it uses % by 0, which only the plugin can play"
    elif -code in (signal.SIGSEGV, signal.SIGBUS, signal.SIGILL, signal.SIGABRT) and where is not None:
        why.append(f"{where}, {CRASH}")
    if why:
        if not (finished or code or skipped):
            why.append(CUT_SHORT)
        return {"status": "unsafe", "why": why, **silent}
    if finished:
        return {"status": "safe", "why": [], **silent}
    return {"status": "unchecked",
            "why": [skipped or ("the check stopped early" if ended else "the check took too long")]}


def _library() -> C.CDLL:
    for name in ("libfaust.so.2", "libfaust.so"):
        try:
            return C.CDLL(name)
        except OSError:
            continue
    raise OSError("libfaust is not installed")


_Zone = C.POINTER(C.c_float)
_Box = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p)
_Close = C.CFUNCTYPE(None, C.c_void_p)
_Button = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, _Zone)
_Slider = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, _Zone, C.c_float, C.c_float, C.c_float, C.c_float)
_Meter = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, _Zone, C.c_float, C.c_float)
_Soundfile = C.CFUNCTYPE(None, C.c_void_p, C.c_char_p, C.c_char_p, C.c_void_p)
_Declare = C.CFUNCTYPE(None, C.c_void_p, _Zone, C.c_char_p, C.c_char_p)


class _Glue(C.Structure):   # UIGlue, faust/gui/CInterface.h
    _fields_ = [("ui", C.c_void_p),
                ("tab", _Box), ("horizontal", _Box), ("vertical", _Box), ("close", _Close),
                ("button", _Button), ("check", _Button),
                ("vslider", _Slider), ("hslider", _Slider), ("nentry", _Slider),
                ("hbargraph", _Meter), ("vbargraph", _Meter),
                ("soundfile", _Soundfile), ("declare", _Declare)]


def _say(**what: Any) -> None:
    print(json.dumps(what), flush=True)   # a crash must not lose what came before it


def _play(source: str) -> None:
    lib = _library()
    lib.createCDSPFactoryFromString.restype = lib.createCDSPInstance.restype = C.c_void_p
    error = C.create_string_buffer(4096)
    factory = lib.createCDSPFactoryFromString(b"dsp", source.encode(), 0, None, b"", error, C.c_int(-1))
    if not factory:
        return _say(skipped="it did not compile here")
    dsp = C.c_void_p(lib.createCDSPInstance(C.c_void_p(factory)))
    ins, outs = lib.getNumInputsCDSPInstance(dsp), lib.getNumOutputsCDSPInstance(dsp)
    if ins > MAX_CHANNELS or not 1 <= outs <= MAX_CHANNELS:
        return _say(skipped="it has too many channels")
    lib.initCDSPInstance(dsp, RATE)

    controls: list[tuple[str, Any, float, float, float]] = []   # label, zone, start, low, high

    def button(_ui, label, zone):
        controls.append((label.decode("utf-8", "replace"), zone, 0.0, 0.0, 1.0))

    def slider(_ui, label, zone, start, low, high, _step):
        controls.append((label.decode("utf-8", "replace"), zone, start, low, high))

    box, meter = _Box(lambda *_: None), _Meter(lambda *_: None)
    press, slide = _Button(button), _Slider(slider)
    glue = _Glue(None, box, box, box, _Close(lambda *_: None), press, press, slide, slide, slide,
                 meter, meter, _Soundfile(lambda *_: None), _Declare(lambda *_: None))
    lib.buildUserInterfaceCDSPInstance(dsp, C.byref(glue))

    # Notes own these in an instrument, so they are played and not swept.
    voice = {zone: next((c for c in controls if c[0] in labels), None)
             for zone, labels in voice_contract.zone_labels().items()}
    is_instrument = all(voice.values())
    notes = [c for c in voice.values() if c] if is_instrument else []

    noise = random.Random(1)
    inputs = [(C.c_float * BLOCK)(*(noise.uniform(-0.25, 0.25) for _ in range(BLOCK))) for _ in range(8)]
    silent = (C.c_float * BLOCK)()
    outputs = [(C.c_float * BLOCK)() for _ in range(MAX_CHANNELS)]
    out_pointers = (_Zone * MAX_CHANNELS)(*(C.cast(o, _Zone) for o in outputs))
    sources = [(_Zone * MAX_CHANNELS)(*[C.cast(x, _Zone)] * MAX_CHANNELS) for x in (*inputs, silent)]

    moves = False                                    # any output that isn't a constant
    growing: list[tuple[str, Any, float]] = []       # settings to hear for longer

    def listen(half_seconds: int, deadline: float = math.inf) -> tuple[str | None, bool]:
        """(what is wrong, whether it was still getting louder)"""
        nonlocal moves
        loud = []   # the loudest of each half-second
        for block in range(half_seconds * HALF_SECOND):
            if block % HALF_SECOND == 0:
                if time.monotonic() > deadline:
                    break
                loud.append(0.0)
            if is_instrument:
                voice["gate"][1][0] = 1.0 if block < LISTEN * HALF_SECOND * 3 // 4 else 0.0
            lib.computeCDSPInstance(dsp, BLOCK, sources[block % len(inputs)], out_pointers)
            moves = moves or any(max(out) - min(out) > 1e-5 for out in outputs[:outs])
            for out in outputs[:outs]:
                loudest = max(max(out), -min(out))
                # max() can pass over a NaN, and a sum can't.
                if not math.isfinite(sum(out)):
                    return "the output is not a number", False
                if loudest > TOO_LOUD:
                    return "the output goes far above full scale", False
                loud[-1] = max(loud[-1], loudest)
        return None, len(loud) >= 3 and loud[-1] > 1.03 * loud[-3] > 0

    def put(control: Any = None, end: float = 0.0) -> None:
        lib.instanceClearCDSPInstance(dsp)
        for _label, zone, start, _low, _high in controls:
            zone[0] = start
        if is_instrument:
            # As FaustEngine::noteOn: "freq" is in Hz and "key" a note, "gain" is 0 to 1 and
            # "vel" 0 to 127.
            voice["freq"][1][0] = 220.0 if voice["freq"][0] == "freq" else 57.0
            voice["gain"][1][0] = 0.8 if voice["gain"][0] == "gain" else 100.0
        if control:
            control[1][0] = end

    def at(where: str, control: Any = None, end: float = 0.0) -> None:
        _say(at=where)
        put(control, end)
        found, louder = listen(LISTEN)
        if found:
            _say(found=found)
        elif louder:
            growing.append((where, control, end))

    at(START)
    if not moves:
        _say(silent=True)
    for control in controls:
        label, _zone, start, low, high = control
        if any(control is note for note in notes):
            continue
        for end, name in ((low, "lowest"), (high, "highest")):
            if end == start:
                continue   # already heard
            at(f'with "{label}" at its {name} ({end:g})', control, end)
    if not moves:
        return _say(skipped="it makes no sound at any setting")
    _say(end=True)

    # An echo that feeds back a little too much needs longer to show it. Last, so that a
    # patch that only swells slowly can't keep the other settings from being heard.
    deadline = time.monotonic() + EXTRA_S
    for where, control, end in growing:
        _say(at=where)
        put(control, end)
        if found := listen(LONGEST, deadline)[0]:
            _say(found=found)


def _limits() -> None:
    # If the plugin stops generate.py, nothing is left to stop this.
    resource.setrlimit(resource.RLIMIT_CPU, (3 * int(TIMEOUT_S), 3 * int(TIMEOUT_S)))
    # Many systems save a dump of a program that crashes, and it isn't over until they have.
    # That could take longer than the check may, and then the crash would read as "too slow".
    # (RLIMIT_CORE doesn't stop a dump that goes to a program, prctl(2) does.)
    C.CDLL(None).prctl(PR_SET_DUMPABLE, 0, 0, 0, 0)


if __name__ == "__main__":
    _limits()
    try:
        _play(sys.stdin.read())
    except OSError as exc:
        _say(skipped=str(exc))
    # Everything has been said. Stop here, before Python and libfaust clean up after
    # themselves: a crash in that would be blamed on the last setting played (PF-108).
    os._exit(0)
