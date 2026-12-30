#!/usr/bin/env python3
"""The six things a user does, each with what can go wrong, checked in one go.

    tools/check.sh loops            after building the test programs in host/build

A fault counts only if every line that checks it was printed as OK, and none as failed. So a
test that is renamed, skipped or cut turns its row red here instead of vanishing quietly.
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

# loop -> [(what goes wrong, where it is checked, how each line that checks it begins)]
# For pytest: each test, which has to pass with all of its parameters.
LOOPS: dict[str, list[tuple[str, ...]]] = {
    "Make": [
        ("the model fails", EDITOR, "the failure reached the error region"),
        ("the patch doesn't compile", EDITOR, "PF-022: the failed compile did NOT overwrite the source of record"),
        ("Generate is clicked five times", EDITOR, "only the LAST submit published"),
        ("the provider is down or out of quota", PYTHON,
         "tests/test_providers_unit.py::TestPostBackoff::test_retries_server_errors",
         "tests/test_providers_unit.py::TestPostBackoff::test_daily_quota_is_classified_without_sleeping",
         "tests/test_generation_budget.py::TestTypedReason::test_rate_limited_is_reported_as_rate_limited"),
        ("the provider is too slow", PYTHON,
         "tests/test_generation_budget.py::TestTerminatesUnderTheHostCap::test_every_call_stalling_still_returns_before_the_host_cap",
         "tests/test_generation_budget.py::TestTerminatesUnderTheHostCap::test_a_pathological_patch_cannot_hang_the_faust_compiler"),
        ("the answer is cut off", PYTHON,
         "tests/test_truncation_detection.py::TestGenerateHandlesTruncation::test_persistent_truncation_reports_reason_truncated"),
        ("no Faust", PYTHON, "tests/test_setup_check.py::test_no_faust_costs_no_model_call"),
        ("a full disk", PYTHON, "tests/test_setup_check.py::test_a_full_disk_costs_no_model_call",
         "tests/test_setup_check.py::test_an_almost_full_disk_is_full"),
        ("a refused key, or no internet", PYTHON, "tests/test_setup_check.py::test_only_a_setup_problem_gets_a_fix",
         "tests/test_setup_check.py::test_the_real_sdks_errors_are_recognised"),
        ("no Python", EDITOR, "and so has a missing Python"),
    ],
    "Change": [
        ("an Add or Redo fails", EDITOR, "and it sounds the same"),
        ("the patch is too large to add to", PYTHON,
         "tests/test_generate_unit.py::TestGenerateJsonRefineModePreflight::test_surgical_oversized_is_refused_not_dropped"),
        ("and the user is told", EDITOR, "the refused-source flag is published"),
    ],
    "Compare": [
        ("the second version doesn't compile", EDITOR, "A is still the patch"),
        ("something interrupts the switch", EDITOR, "the window closes during a switch"),
    ],
    "Play": [
        ("the patch makes invalid audio", GUARD, "NaN input latches mute", "NaN input -> all-finite output"),
        ("the patch runs away", GUARD, "sustained over-scale trips the runaway watchdog"),
        ("a knob's end breaks it", PYTHON,
         "tests/test_knob_ends.py::test_it_finds_what_breaks_and_where",
         "tests/test_knob_ends.py::test_a_repair_has_to_be_certainly_better",
         "tests/test_knob_ends.py::test_whatever_goes_wrong_in_the_repair_the_user_keeps_the_first"),
        ("a knob makes it divide by zero", SOUND, "7 % 0 gives 0"),
        ("a note is held while the patch changes", SOUND, "once the key is up, nothing sounds"),
        ("two copies play at once", SOUND, "one copy sounds exactly as it does alone", "a copy on its own makes a sound"),
        ("the patch changes inside a block", SWAP, "one effect replaces another"),
    ],
    "Keep": [
        ("the project is closed and opened", EDITOR, "slot 1 came back at its SAVED"),
        ("the project is from an old version", STATE, "v1: Faust source restored"),
        ("the project is from a newer version", EDITOR, "the window says what to do"),
        ("the saved patch doesn't compile", STATE, "and so is every knob"),
        ("it is saved during a compile", STATE, "saved while the project was still compiling"),
        ("a project is opened during a compile", STATE, "an older patch never takes its place",
         "nothing plays, and the reason is told"),
        ("a new patch comes before audio starts", STATE, "it stays when audio starts",
         "also if it was still compiling then", "also if that was only known after audio started"),
    ],
    "In a DAW": [
        ("the host stops and starts", SWAP, "the host restarts mid-swap"),
        ("the sample rate changes", SWAP, "the rate changes mid-swap"),
        ("the window closes while generating", EDITOR, "the new patch goes live with no window",
         "a new window shows its knob", "the next window says why"),
        ("another project is opened while generating", EDITOR, "and its patch stays"),
        ("the plugin is removed while generating", EDITOR, "teardown returned promptly", "the plugin is removed at once"),
        ("the window closes during a compile", EDITOR, "the compile is still running when the window closes",
         "a new window shows its two knobs"),
        ("a compile never ends", STATE, "a compile that never ends is stopped",
         "the old patch plays on after it", "the plugin closes during a compile that never ends"),
        ("the compiler crashes", STATE, "the old patch plays on after the crash"),
    ],
}

# Known gaps, said out loud on every run. The step is in issue #151.
OPEN = [
    ("In a DAW", "two windows of one plugin", "PF-084"),
]


Checks = list[tuple[str, bool]]   # what was checked, and whether it passed


def run(name: str, build: Path) -> tuple[bool, Checks, str]:
    """(it passed, its checks, what to read if it didn't)"""
    env = {**os.environ, "ASAN_OPTIONS": os.environ.get("ASAN_OPTIONS", "detect_leaks=0")}
    if name == PYTHON:
        tests = sorted({test for rows in LOOPS.values() for _, where, *names in rows if where == PYTHON for test in names})
        command = [sys.executable, "-m", "pytest", "-v", "--color=no", "-m", "not integration", *tests]
    else:
        program = next(iter(sorted(build.glob(f"{name}_artefacts/**/{name}"))), None)
        if program is None:
            return False, [], f"{name} is not built in {build}"
        command = [str(program)]
        if os.environ.get("PF_LD_PRELOAD"):   # CI pins the CPU that patches are compiled for
            command = ["env", f"LD_PRELOAD={os.environ['PF_LD_PRELOAD']}", *command]
        if name == EDITOR and not os.environ.get("DISPLAY") and shutil.which("xvfb-run"):
            command = ["xvfb-run", "-a", *command]
    try:
        done = subprocess.run(command, cwd=ROOT, env=env, capture_output=True, text=True, errors="replace", timeout=600)
    except subprocess.TimeoutExpired:
        return False, [], f"{name} didn't finish in 10 minutes"
    if name == PYTHON:
        found = re.finditer(r"^(\S+?::\S+?)(?:\[.*\])? (PASSED|FAILED|ERROR|SKIPPED|XFAIL|XPASS)\b", done.stdout, re.M)
        checks = [(m[1], m[2] == "PASSED") for m in found]
    else:
        found = re.finditer(r"\[ ?(OK|FAIL) ?\] (.*)$", done.stdout, re.M)
        checks = [(m[2].strip(), m[1] == "OK") for m in found]
    if done.returncode == 0:
        return True, checks, ""
    failed = "".join(f"  [FAIL] {what}\n" for what, passed in checks if not passed)
    return False, checks, failed + (done.stdout + done.stderr)[-1500:]


def is_covered(line: str, name: str, checks: Checks) -> bool:
    """Checked at least once, and passed every time."""
    results = [passed for what, passed in checks if (what == line if name == PYTHON else what.startswith(line))]
    return bool(results) and all(results)


def main(argv: list[str]) -> int:
    build = Path(argv[0]) if argv else ROOT / "host" / "build"
    names = sorted({where for rows in LOOPS.values() for _, where, *_ in rows})
    with ThreadPoolExecutor(2) as pool:   # the swap model times real threads, so not all at once
        results = dict(zip(names, pool.map(lambda name: run(name, build), names)))
    missing = 0
    for loop, rows in LOOPS.items():
        print(loop)
        for fault, where, *lines in rows:
            bad = [line for line in lines if not is_covered(line, where, results[where][1])]
            missing += bool(bad)
            print(f"  {'FAIL' if bad else 'ok  '}  {fault}"
                  + (f"  ({where}: \"{bad[0]}\" failed or never ran)" if bad else ""))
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
