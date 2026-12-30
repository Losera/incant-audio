#!/usr/bin/env python3
"""What merged since the human was last caught up, grouped by part of the app.

    tools/catch_up.py          print it (tools/status_digest.sh does this for /orient)
    tools/catch_up.py --mark   record that the human is caught up to origin/main

PARTS is the map of the app: what each part promises, its files, and what proves it.
tests/test_catch_up.py fails when a product file belongs to no part, so new code has to be
placed on the map. The promises are prose, and nothing checks them against the code.

The mark is local to one checkout and untracked. Without one, this covers DEFAULT_DAYS and
says so. It reports merges, not whether anyone understood them.
"""
from __future__ import annotations

import datetime
import fnmatch
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MARK = ROOT / ".claude" / "catch-up.json"
DEFAULT_DAYS = 14
SHOWN = 5  # titles per part

# name, promise, files, proof. The first match wins, so the order matters.
PARTS = (
    ("Faces", "Draws a generated plugin's knobs and look.",
     ("host/Source/ParamGrid*", "host/Source/ArchetypeLayout.h", "host/Source/*LookAndFeel.h",
      "host/Source/GKnobGeometry.h", "host/Source/UiIr.h", "host/Source/Theme*", "llm/ui_face.py",
      "llm/prompts/ui_face_prompt.md"),
     "host/tests/ParamGridLayoutTest.cpp"),
    ("Maker", "Turns your words into Faust code that compiles, and retries when it doesn't.",
     ("llm/*",), "tests/test_generate_unit.py"),
    ("Sound engine", "Compiles a patch and swaps it in without stopping the audio.",
     ("host/Source/FaustEngine.*", "host/Source/OutputGuard.*", "host/Source/NoteRing.h",
      "host/Source/LoudnessMatch.h", "host/Source/AotEmit.h",
      "host/Source/VoiceContract.generated.h"),
     "host/tests/SwapModelTest.cpp"),
    ("Knobs", "Ties the 64 fixed knobs a DAW sees to whatever the patch has.",
     ("host/Source/Param*",), "host/tests/ParamMapTest.cpp"),
    ("Project", "Holds the plugin together, and saves and reopens your work.",
     ("host/Source/PluginProcessor.*", "host/Source/PluginConfig.h"),
     "host/tests/StatePersistenceTest.cpp"),
    ("Problem reports", "Saves what went wrong to a file on your machine, so it can be fixed.",
     ("host/Source/EventLog.h", "host/Source/ProblemReport.h", "host/Source/ReportPanel.h"),
     "host/tests/OfflineRenderTest.cpp"),
    ("Window", "Everything you click and type in.",
     ("host/Source/PluginEditor.*", "host/Source/*Panel.*", "host/Source/CompareStrip.h",
      "host/Source/SoundfetchClient.*", "host/Source/Subprocess.h",
      "host/Source/GenerationProfiles.generated.h"),
     "host/tests/EditorSessionTest.cpp"),
    ("Checks", "Finds out when any of the above breaks.",
     ("tests/*", "host/tests/*", "bench/*", "tools/*", ".github/*"), "tools/check.sh"),
    ("Notes and setup", "Records, docs, rules for agents, and the build.", ("*",), ""),
)
PRODUCT_DIRS = ("host/Source/", "llm/")


def part_of(path: str) -> str:
    return next(name for name, _, globs, _ in PARTS
                if any(fnmatch.fnmatchcase(path, g) for g in globs))


def git(*args: str) -> str:
    p = subprocess.run(["git", *args], cwd=ROOT, capture_output=True, text=True, timeout=20)
    if p.returncode != 0:
        raise RuntimeError(f"git {args[0]}: {(p.stderr.strip() or 'failed').splitlines()[0]}")
    return p.stdout.strip()


def target() -> str:
    try:
        return git("rev-parse", "--verify", "origin/main^{commit}")
    except RuntimeError:
        return git("rev-parse", "HEAD")


def start(tip: str) -> tuple[list[str], str]:
    """The revisions to read, and what to call them."""
    if not MARK.exists():
        note = "no catch-up recorded in this checkout"
    else:
        try:
            mark = json.loads(MARK.read_text())
            git("merge-base", "--is-ancestor", mark["head"], tip)
            return [f"{mark['head']}..{tip}"], f"since your last catch-up on {mark['date']}"
        except (RuntimeError, ValueError, KeyError, TypeError, OSError):
            note = "the recorded catch-up can't be used"
    return [f"--since={DEFAULT_DAYS} days ago", tip], f"in the last {DEFAULT_DAYS} days ({note})"


def landed(revs: list[str]) -> list[tuple[str, list[str]]]:
    """(title, files) for each step along main. A merge's title is its pull request's."""
    out = []
    for sha in git("rev-list", "--first-parent", *revs).split():
        subject, _, body = git("show", "-s", "--format=%s%n%b", sha).partition("\n")
        if subject.startswith("Merge pull request #"):
            title = next((ln for ln in body.splitlines() if ln.strip()), subject)
            subject = f"{title.strip()} ({subject.split()[3]})"
        # -m --first-parent: what the merge brought to main, and the first commit works too.
        files = git("show", "-m", "--first-parent", "--name-only", "--format=", sha)
        out.append((subject, files.splitlines()))
    return out


def report() -> str:
    revs, label = start(target())
    changes = landed(revs)
    lines = [f"### Catch-up — {len(changes)} change(s) merged {label}"]
    for name, promise, _, proof in PARTS:
        titles = [t for t, files in changes if any(part_of(f) == name for f in files)]
        if not titles or name == PARTS[-1][0]:
            continue
        lines.append(f"- **{name}** ({len(titles)}): {promise}"
                     + (f" Proof: `{proof}`." if proof else ""))
        if name == "Checks":  # nearly every change touches one, so the titles only repeat
            continue
        lines += [f"  - {t}" for t in titles[:SHOWN]]
        if len(titles) > SHOWN:
            lines.append(f"  - and {len(titles) - SHOWN} more")
    if git("rev-parse", "--is-shallow-repository") == "true":
        lines.append("> This is a shallow clone, so changes may be missing above.")
    return "\n".join(lines)


def main(argv: list[str]) -> int:
    if argv not in ([], ["--mark"]):
        print(__doc__, file=sys.stderr)
        return 2
    try:
        if argv:
            head = target()
            MARK.write_text(json.dumps({"head": head, "date": str(datetime.date.today())}) + "\n")
            print(f"Caught up to {head[:7]}.")
        else:
            print(report())
    except (RuntimeError, OSError, subprocess.TimeoutExpired) as exc:
        print(f"### Catch-up — UNKNOWN\n> Could not work out what merged: {exc}")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
