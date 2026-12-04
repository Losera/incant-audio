#!/usr/bin/env python3
"""Report whether deck's two check lanes still cover each other.

WHY. deck runs `checks.fast` at the end of every agent turn and appends
`checks.pr` before opening a PR (lib/deck_loop.py:223-240). PluginForge's `fast`
lane is the unit suite MINUS five slow files, and its `pr` lane runs
`tools/check.sh full`, including the whole unit suite and the native checks.

That split is correct and deliberate: `tools/check.sh fast` measures 127s on this
machine (2026-11-26), and deck's own guidance for a per-turn check is "keep it
under a minute". The split lane measured 35.6s in the adoption worktree.

THE DRIFT IT CATCHES. Add a new slow test file, add `--ignore=` for it in `fast`
to keep the turn-end gate quick, and forget to name it in `pr` -- and that file
now runs in NO deck lane at all, silently, while both lanes report green. That is
the same defect class as issue #122: a lane that passes while quietly not running the
thing you care about. Issue #122 was the loud version (22 collection errors); this
is the silent one, and silent is worse, because a short green report reads like
good news (tools/status_digest.sh:19-22).

So the invariant is narrow and decidable:

    every path `fast` ignores must be named in `pr`, and every path either lane
    names must exist on disk.

REPORT-ONLY BY DEFAULT, and that is the whole design -- `--check` is the only way
to get a non-zero exit. The config lives OUTSIDE the repo
(~/.config/deck/projects/<project>.toml, by deck's own choice,
lib/deck_loop.py:6) and is therefore absent in CI and on any other machine. A hard
gate here would be red in CI forever and red on any machine that has not adopted
deck, which is precisely how a control gets commented out (COLLABORATION.md
section 9).

NOT COVERED: whether the commands in either lane are the RIGHT checks, whether
they pass, or whether `tools/check.sh fast` itself still runs what CI runs
(tests/test_control_wiring.py::TestLadderRunsWhatCIRuns owns that). This compares
two lists of filenames and nothing more.
"""
from __future__ import annotations

import argparse
import os
import re
import shlex
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# deck's project key is the repo-root basename -- but inside tmux the SESSION NAME
# wins (bin/deck:37-40), which is a real hazard: a session named anything else
# reads a different config, and an empty `checks.fast` means no gate at all.
def project_name(root: Path) -> str:
    """Use the main checkout's name, including when run in a linked worktree."""
    result = subprocess.run(
        ["git", "-C", str(root), "rev-parse", "--path-format=absolute", "--git-common-dir"],
        capture_output=True, text=True, timeout=10,
    )
    name = Path(result.stdout.strip()).parent.name if result.returncode == 0 else root.name
    return re.sub(r"[^a-zA-Z0-9_-]", "_", name)


DEFAULT_PROJECT = project_name(ROOT)
CONFIG_ROOT = Path(
    os.environ.get("DECK_CONFIG", Path.home() / ".config" / "deck" / "projects")
)

# Test seam, mirroring PLUGINFORGE_CI_RUNS_JSON and PLUGINFORGE_TOOLCHAIN_JSON.
CONFIG_OVERRIDE = "PLUGINFORGE_DECK_CONFIG"

_IGNORE_RE = re.compile(r"--ignore[= ](\S+)")
# A bare pytest target: a path ending .py that is not an --ignore= value or a flag.
_TARGET_RE = re.compile(r"(?<![\w=])(tests/[A-Za-z0-9_./-]+\.py)")


def config_path(project: str = DEFAULT_PROJECT) -> Path:
    override = os.environ.get(CONFIG_OVERRIDE)
    if override:
        return Path(override)
    return CONFIG_ROOT / f"{project}.toml"


def load_lanes(path: Path) -> tuple[list[str], list[str]]:
    data = tomllib.loads(path.read_text())
    checks = data.get("checks", {}) or {}
    if not isinstance(checks, dict):
        raise ValueError("checks must be a TOML table")
    lanes = []
    for name in ("fast", "pr"):
        commands = checks.get(name, [])
        if not isinstance(commands, list) or any(
            not isinstance(command, str) or not command.strip() for command in commands
        ):
            raise ValueError(f"checks.{name} must be an array of nonempty commands")
        lanes.append(commands)
    return lanes[0], lanes[1]


def ignored_paths(commands: list[str]) -> set[str]:
    out: set[str] = set()
    for cmd in commands:
        out.update(_IGNORE_RE.findall(cmd))
    return out


def named_paths(commands: list[str]) -> set[str]:
    """Explicit test targets, excluding anything that is an --ignore= value."""
    out: set[str] = set()
    for cmd in commands:
        ignored = set(_IGNORE_RE.findall(cmd))
        for hit in _TARGET_RE.findall(cmd):
            if hit not in ignored:
                out.add(hit)
    return out


# A lane can cover the ignored files two ways: by naming each one, or by invoking
# the project's own ladder, which runs the whole of tests/ (tools/check.sh:58-65).
# Treating only the first as coverage would make `pr = ['tools/check.sh full']`
# -- the stronger configuration -- report as a total coverage failure.
def ladder_levels(commands: list[str]) -> set[str]:
    """Recognize direct ladder invocations, never an echo or a shell fragment."""
    out: set[str] = set()
    for cmd in commands:
        try:
            words = shlex.split(cmd)
        except ValueError:
            continue
        if words and words[0] == "bash":
            words = words[1:]
        if (len(words) == 2 and words[0] in {"tools/check.sh", "./tools/check.sh"}
                and words[1] in {"fast", "full", "audio"}):
            out.add(words[1])
    return out


def ladder_ignored(root: Path = ROOT) -> set[str]:
    """Paths the LADDER ITSELF excludes, read from tools/check.sh.

    Without this the coverage claim was circular, and an independent review
    demonstrated it on 2026-11-27 rather than arguing it: patch `check.sh`'s own
    pytest line to carry `--ignore=tests/test_pitch_gate.py`, and analyse() still
    reported `uncovered: []` while an actual collection of that same command
    reported "no tests collected" for the file. Both lanes green, the test
    running nowhere -- the exact silent-shrink this script exists to catch,
    hiding inside the script's own escape hatch.

    Read errors propagate so the CLI reports unknown coverage rather than
    treating an unreadable ladder as one that excludes nothing.
    """
    path = root / "tools" / "check.sh"
    text = path.read_text()
    out: set[str] = set()
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("#") or "pytest" not in stripped:
            continue
        out.update(_IGNORE_RE.findall(stripped))
    return out


def session_name() -> str | None:
    """Only inspect an existing tmux session; never start one."""
    if not os.environ.get("TMUX"):
        return None
    try:
        result = subprocess.run(["tmux", "display-message", "-p", "#S"],
                                capture_output=True, text=True, timeout=5)
    except (OSError, subprocess.TimeoutExpired):
        return "<unavailable>"
    return result.stdout.strip() if result.returncode == 0 else "<unavailable>"


def analyse(fast: list[str], pr: list[str], root: Path = ROOT) -> dict:
    ignored = ignored_paths(fast)
    covered = named_paths(pr)
    levels = ladder_levels(pr)
    # fast/full/audio are cumulative, so any of the three runs the unit suite --
    # MINUS whatever the ladder itself excludes. A file ignored by both the deck
    # lane and the ladder runs in neither, however green both look.
    by_ladder = bool(levels)
    ladder_ign = ladder_ignored(root) if by_ladder else set()
    if by_ladder:
        uncovered = sorted((ignored & ladder_ign) - covered)
    else:
        uncovered = sorted(ignored - covered)
    # Existence is checked over every path EITHER lane names, including the fast
    # lane's positional targets -- which were collected by nothing before
    # 2026-11-28, so `fast = ['pytest tests/test_does_not_exist.py']` reported
    # "every path either lane names exists" while that same command exited 4.
    # fast_named deliberately does NOT join `covered`: the fast lane naming a
    # file is not PR-lane coverage, and folding it in would let fast vouch for a
    # file the PR lane never runs -- the silent shrink this script exists to catch.
    fast_named = named_paths(fast)
    missing = sorted(p for p in (ignored | covered | fast_named)
                     if not (root / p).exists())
    return {
        "fast_commands": len(fast),
        "pr_commands": len(pr),
        "ignored_by_fast": sorted(ignored),
        "named_by_fast": sorted(fast_named),
        "named_by_pr": sorted(covered),
        "pr_ladder_levels": sorted(levels),
        "covered_by_ladder": by_ladder,
        "ignored_by_ladder": sorted(ladder_ign),
        "uncovered": uncovered,
        "nonexistent": missing,
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true",
                    help="exit non-zero on a finding (default: report only)")
    ap.add_argument("--project", default=DEFAULT_PROJECT)
    args = ap.parse_args(argv)

    session = session_name()
    mismatch = session is not None and session != args.project
    if mismatch:
        print(f"deck session MISMATCH: {session!r}; expected {args.project!r}.")
        print("  deck selects configuration by tmux session name; the intended gate may be OFF.")

    path = config_path(args.project)
    if not path.exists():
        print(f"deck lanes: no config at {path} -- deck not adopted here, nothing to check.")
        print("  (This is the expected state in CI and on any machine without deck.)")
        return 1 if args.check and mismatch else 0

    try:
        fast, pr = load_lanes(path)
    except (OSError, ValueError) as exc:
        print(f"deck lanes: CANNOT READ {path}: {exc}")
        # An unreadable config is a real finding: deck itself swallows this error
        # and silently falls back to NO checks (lib/deck_loop.py:61-64).
        return 1 if args.check else 0

    if not fast:
        print(f"deck lanes: {path} defines no checks.fast -- deck's turn-end gate is OFF")
        print("  (lib/deck_loop.py:186-188 returns no gate when the list is empty.)")
        return 1 if args.check else 0

    try:
        res = analyse(fast, pr)
    except OSError as exc:
        print(f"deck lanes: cannot determine coverage: {exc}")
        return 1 if args.check else 0

    print(f"deck lanes for {args.project}  ({path})")
    print(f"  fast: {res['fast_commands']} command(s), ignoring {len(res['ignored_by_fast'])} path(s)")
    print(f"  pr:   {res['pr_commands']} command(s), naming {len(res['named_by_pr'])} path(s)")

    findings = mismatch

    if res["uncovered"]:
        findings = True
        print("\n  UNCOVERED -- ignored by fast and never named by pr:")
        for p in res["uncovered"]:
            print(f"    {p}")
        print("  These run in NO deck lane. Both lanes still report green.")
    elif res["covered_by_ladder"]:
        lv = ", ".join(res["pr_ladder_levels"])
        if res["ignored_by_ladder"]:
            print(f"  ok  pr runs the ladder ({lv}); it excludes "
                  f"{len(res['ignored_by_ladder'])} path(s), none of them ignored by fast")
        else:
            print(f"  ok  pr runs the ladder ({lv}), which excludes nothing itself")
    else:
        print("  ok  every path fast ignores is named by pr")

    if res["nonexistent"]:
        findings = True
        print("\n  STALE -- named by a lane but not on disk:")
        for p in res["nonexistent"]:
            print(f"    {p}")
        print("  A lane naming a deleted file is a lane that silently shrank.")
    else:
        print("  ok  every path either lane names exists")

    if findings and args.check:
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
