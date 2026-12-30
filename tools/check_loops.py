#!/usr/bin/env python3
"""The six things a user does, each with what can go wrong, checked in one go.

    tools/check.sh loops            after building the test programs in host/build

A fault counts only if the line that checks it was printed as OK. So a test that is
renamed, skipped or cut turns its row red here instead of vanishing quietly.
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
EDITOR, SOUND, STATE, SWAP, GUARD, PYTHON = (
    "EditorSessionTest", "OfflineRenderTest", "StatePersistenceTest", "SwapModelTest", "OutputGuardTest", "pytest")

# loop -> [(what goes wrong, where it is checked, how the line that checks it begins)]
LOOPS: dict[str, list[tuple[str, str, str]]] = {
    "Make": [
        ("the model fails", EDITOR, "the failure reached the error region"),
        ("the patch doesn't compile", EDITOR, "PF-022: the failed compile did NOT overwrite the source of record"),
        ("Generate is clicked five times", EDITOR, "only the LAST submit published"),
        ("the provider is down or out of quota", PYTHON, "tests/test_providers_unit.py"),
        ("the provider is too slow", PYTHON, "tests/test_generation_budget.py"),
        ("the answer is cut off", PYTHON, "tests/test_truncation_detection.py"),
        ("no Faust, a full disk, a bad key", PYTHON, "tests/test_setup_check.py"),
        ("no Python", EDITOR, "and so has a missing Python"),
    ],
    "Change": [
        ("an Add or Redo fails", EDITOR, "and it sounds the same"),
        ("the patch is too large to add to", EDITOR, "the refused-source flag is published"),
    ],
    "Compare": [
        ("the second version doesn't compile", EDITOR, "A is still the patch"),
        ("something interrupts the switch", EDITOR, "the window closes during a switch"),
    ],
    "Play": [
        ("the patch makes invalid audio", GUARD, "NaN input latches mute"),
        ("the patch runs away", GUARD, "sustained over-scale trips the runaway watchdog"),
        ("a knob's end breaks it", PYTHON, "tests/test_knob_ends.py"),
        ("a knob makes it divide by zero", SOUND, "7 % 0 gives 0"),
        ("a note is held while the patch changes", SOUND, "once the key is up, nothing sounds"),
        ("two copies play at once", SOUND, "one copy sounds exactly as it does alone"),
        ("the patch changes inside a block", SWAP, "one effect replaces another"),
    ],
    "Keep": [
        ("the project is closed and opened", EDITOR, "slot 1 came back at its SAVED"),
        ("the project is from an old version", STATE, "v1: Faust source restored"),
        ("the project is from a newer version", EDITOR, "the window says what to do"),
        ("the saved patch doesn't compile", STATE, "and so is every knob"),
        ("it is saved during a compile", STATE, "saved while the project was still compiling"),
    ],
    "In a DAW": [
        ("the host stops and starts", SWAP, "the host restarts mid-swap"),
        ("the sample rate changes", SWAP, "the rate changes mid-swap"),
        ("the window closes while generating", EDITOR, "destroying the editor mid-generation did not crash"),
        ("the window closes during a compile", EDITOR, "a new window shows its two knobs"),
    ],
}

# Known gaps, said out loud on every run. The step is in issue #151.
OPEN = [
    ("In a DAW", "a compile that never ends, and closing the plugin during it", "step 5"),
    ("In a DAW", "a generation goes on with the window closed (today it is cancelled)", "step 7"),
    ("In a DAW", "two windows of one plugin", "PF-084"),
]


def lines_that_passed(output: str) -> set[str]:
    return {m[1].strip() for m in re.finditer(r"^\s*\[ ?OK ?\] (.*)$", output, re.M)}


def run(name: str, build: Path) -> tuple[bool, set[str], str]:
    """(it passed, what it checked, the end of its output if it didn't pass)"""
    env = {**os.environ, "ASAN_OPTIONS": os.environ.get("ASAN_OPTIONS", "detect_leaks=0")}
    if name == PYTHON:
        files = sorted({line for rows in LOOPS.values() for _, where, line in rows if where == PYTHON})
        command = [sys.executable, "-m", "pytest", "-q", "-rA", "-m", "not integration", *files]
    else:
        program = next(iter(sorted(build.glob(f"{name}_artefacts/**/{name}"))), None)
        if program is None:
            return False, set(), f"{name} is not built in {build}"
        command = [str(program)]
        if os.environ.get("PF_LD_PRELOAD"):   # CI pins the CPU that patches are compiled for
            command = ["env", f"LD_PRELOAD={os.environ['PF_LD_PRELOAD']}", *command]
        if name == EDITOR and not os.environ.get("DISPLAY") and shutil.which("xvfb-run"):
            command = ["xvfb-run", "-a", *command]
    try:
        done = subprocess.run(command, cwd=ROOT, env=env, capture_output=True, text=True, errors="replace", timeout=600)
    except subprocess.TimeoutExpired:
        return False, set(), f"{name} didn't finish in 10 minutes"
    if name == PYTHON:
        # A file counts when something in it ran and nothing in it failed.
        ran = {m[1] for m in re.finditer(r"^PASSED (\S+?)::", done.stdout, re.M)}
        bad = {m[1] for m in re.finditer(r"^(?:FAILED|ERROR) (\S+?)(?:::|\s|$)", done.stdout, re.M)}
        passed = ran - bad
    else:
        passed = lines_that_passed(done.stdout)
    return done.returncode == 0, passed, "" if done.returncode == 0 else (done.stdout + done.stderr)[-1500:]


def main(argv: list[str]) -> int:
    build = Path(argv[0]) if argv else ROOT / "host" / "build"
    names = sorted({where for rows in LOOPS.values() for _, where, _ in rows})
    with ThreadPoolExecutor(2) as pool:   # the swap model times real threads, so not all at once
        results = dict(zip(names, pool.map(lambda name: run(name, build), names)))
    missing = 0
    for loop, rows in LOOPS.items():
        print(loop)
        for fault, where, line in rows:
            passed = any(found.startswith(line) for found in results[where][1])
            missing += not passed
            print(f"  {'ok  ' if passed else 'FAIL'}  {fault}" + ("" if passed else f"  ({where}: \"{line}\" wasn't checked)"))
        for open_loop, fault, step in OPEN:
            if open_loop == loop:
                print(f"  open  {fault}  ({step})")
    broken = [name for name, (passed, _, _) in results.items() if not passed]
    for name in broken:
        print(f"\n{name} failed:\n{results[name][2]}")
    print(f"\n{'FAILED' if missing or broken else 'every fault above is covered and passes'}; {len(OPEN)} open")
    return 1 if missing or broken else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
