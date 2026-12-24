#!/usr/bin/env python3
"""Exercise installed bd in disposable repos; never initialize the caller's repo.

This is opt-in acceptance evidence, not part of the fast lane. Workspaces and
Dolt backups are retained under /tmp for inspection. No remote is configured.
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


def run(cwd: Path, *args: str, env: dict[str, str]) -> str:
    result = subprocess.run(args, cwd=cwd, env=env, capture_output=True,
                            text=True, timeout=120)
    if result.returncode:
        raise RuntimeError(f"{args[0:3]} exited {result.returncode}: "
                           f"{result.stderr[-2000:]} {result.stdout[-2000:]}")
    return result.stdout.strip()


def git(cwd: Path, *args: str, env: dict[str, str]) -> str:
    return run(cwd, "git", *args, env=env)


def bd(cwd: Path, *args: str, env: dict[str, str]) -> str:
    return run(cwd, "bd", "--sandbox", *args, env=env)


def initialize(cwd: Path, env: dict[str, str]) -> None:
    bd(cwd, "init", "--stealth", "--skip-agents", "--skip-hooks",
       "--non-interactive", "--role", "maintainer", "--prefix", "pfpilot", env=env)


def guard_snapshot(repo: Path, env: dict[str, str]) -> dict:
    """State init must preserve, including pre-existing staged user work."""
    protected = {}
    def contents(file: Path) -> dict:
        return {"hex": file.read_bytes().hex(), "mode": file.stat().st_mode & 0o777}

    for rel in ("CLAUDE.md", "AGENTS.md", ".claude", ".codex", ".cursor", ".agents"):
        path = repo / rel
        for file in sorted(path.rglob("*")) if path.is_dir() else [path]:
            if file.is_file():
                protected[str(file.relative_to(repo))] = contents(file)
    hooks = repo / ".git" / "hooks"
    protected.update({str(p.relative_to(repo)): contents(p)
                      for p in sorted(hooks.iterdir()) if p.is_file()})
    return {
        "head": git(repo, "rev-parse", "HEAD", env=env),
        "index": git(repo, "ls-files", "--stage", env=env),
        "staged": git(repo, "diff", "--cached", "--binary", env=env),
        "unstaged": git(repo, "diff", "--binary", env=env),
        "hooks_path": subprocess.run(["git", "config", "--get", "core.hooksPath"],
                                     cwd=repo, env=env, capture_output=True,
                                     text=True, timeout=10).stdout,
        "protected": protected,
        "untracked": (repo / "personal.bin").read_bytes().hex(),
    }


def issue_snapshot(repo: Path, ids: list[str], env: dict[str, str]) -> dict:
    return {
        "issues": json.loads(bd(repo, "show", *ids, "--json", env=env)),
        "comments": {i: json.loads(bd(repo, "comments", i, "--json", env=env)) for i in ids},
        "history": {i: json.loads(bd(repo, "history", i, "--events", "--json", env=env))
                    for i in ids},
        "versions": {i: json.loads(bd(repo, "history", i, "--json", env=env)) for i in ids},
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--inject-side-effect", action="store_true",
                        help="red case: deliberately alter a disposable instruction file")
    args = parser.parse_args()
    root = Path(tempfile.mkdtemp(prefix="pluginforge-beads-pilot-"))
    print(f"Evidence workspace: {root}", flush=True)
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("BEADS_", "BD_", "GIT_", "DECK_"))}
    # Keep the user's credentials, global git settings and beads config out of the probe.
    env.update(HOME=str(root / "home"), XDG_CONFIG_HOME=str(root / "config"),
               GIT_CONFIG_NOSYSTEM="1", GIT_CONFIG_GLOBAL="/dev/null")
    Path(env["HOME"]).mkdir()
    source, restored, backup = (root / name for name in ("source", "restored", "backup"))
    for repo in (source, restored):
        repo.mkdir()
        git(repo, "init", "-q", env=env)
        git(repo, "config", "user.name", "PluginForge acceptance probe", env=env)
        git(repo, "config", "user.email", "probe@example.invalid", env=env)
        (repo / "seed.bin").write_text("committed\n")
        git(repo, "add", "seed.bin", env=env)
        git(repo, "commit", "-qm", "probe baseline", env=env)

    for rel in ("CLAUDE.md", "AGENTS.md", ".claude/settings.json", ".codex/config.toml",
                ".cursor/rules/sentinel.mdc", ".agents/skills/sentinel/SKILL.md"):
        path = source / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('{}\n' if rel.endswith('.json') else '# SENTINEL: preserve exactly\n')
        git(source, "add", rel, env=env)
    git(source, "commit", "-qm", "existing agent configuration", env=env)
    (source / ".git/hooks/pre-commit").write_text("#!/bin/sh\nexit 0\n")
    (source / ".git/hooks/pre-commit").chmod(0o755)
    exclude = source / ".git/info/exclude"
    original_exclude = exclude.read_text() + "\n.personal-data/\n"
    exclude.write_text(original_exclude)
    (source / "seed.bin").write_text("staged user change\n")
    git(source, "add", "seed.bin", env=env)
    (source / "seed.bin").write_text("unstaged user change\n")
    (source / "personal.bin").write_text("untracked user data\n")
    before = guard_snapshot(source, env)
    initialize(source, env)
    if args.inject_side_effect:
        (source / "CLAUDE.md").write_text("INJECTED SIDE EFFECT\n")
    if before != guard_snapshot(source, env):
        raise AssertionError("bd init changed protected instructions, hooks, history or user work")
    if not exclude.read_text().startswith(original_exclude):
        raise AssertionError("bd init overwrote existing repository-local exclusions")
    print("PASS initialization preserved instructions, hooks, HEAD, index and user changes", flush=True)

    blocker = json.loads(bd(source, "create", "Probe prerequisite", "--description",
                            "Pre-work for acceptance only", "--json", env=env))["id"]
    item = json.loads(bd(source, "create", "Probe cleanup", "--description",
                         "Triage prose without starting a branch", "--json", env=env))["id"]
    bd(source, "comments", "add", item, "PLAN: inspect before editing", env=env)
    bd(source, "dep", "add", item, blocker, env=env)
    ready = json.loads(bd(source, "ready", "--json", env=env))
    if item in {i["id"] for i in ready}:
        raise AssertionError("blocked item incorrectly reported ready")
    bd(source, "close", blocker, env=env)
    ready = json.loads(bd(source, "ready", "--json", env=env))
    if item not in {i["id"] for i in ready}:
        raise AssertionError("unblocked item missing from ready")
    before_backup = issue_snapshot(source, [blocker, item], env)
    bd(source, "backup", "init", str(backup), env=env)
    bd(source, "backup", "sync", env=env)
    initialize(restored, env)
    # This is a newly initialized, disposable destination, never the source store.
    bd(restored, "backup", "restore", str(backup), "--force", env=env)
    after_restore = issue_snapshot(restored, [blocker, item], env)
    if before_backup != after_restore:
        (root / "before.json").write_text(json.dumps(before_backup, indent=2))
        (root / "after.json").write_text(json.dumps(after_restore, indent=2))
        raise AssertionError("Dolt restore changed issue, comment, dependency or event history data")
    # Also exercise explicit access from a linked worktree without initializing it.
    worktree = root / "linked"
    git(source, "worktree", "add", "--detach", str(worktree), "HEAD", env=env)
    work_env = dict(env, BEADS_DIR=str(source / ".beads"))
    if issue_snapshot(worktree, [blocker, item], work_env) != before_backup:
        raise AssertionError("linked worktree did not resolve the canonical beads store")
    report = {"bd_version": run(source, "bd", "--version", env=env),
              "workspace": str(root), "initialization_preserved_state": True,
              "backup_restore_equal": True, "linked_worktree_equal": True,
              "snapshot": before_backup}
    (root / "report.json").write_text(json.dumps(report, indent=2) + "\n")
    print("PASS CRUD, comment, dependency, ready, Dolt backup/restore and linked worktree", flush=True)
    print(f"Report: {root / 'report.json'}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
