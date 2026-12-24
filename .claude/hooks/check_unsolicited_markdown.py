#!/usr/bin/env python3
"""PreToolUse hook (Write): blocks NEW prose documents outside the allowlist.

WHY. On 2026-11-26 this repository carried 108 tracked .md files totalling 25,285
lines. 770 of those lines are in an agent's context before any task begins
(CLAUDE.md 234 + COLLABORATION.md 470 + .claude/rules/tier2-evidence.md 66), and
the 11 skill `description:` blocks add ~10.9 KB to every system prompt. The
operator's report was that "a good amount of the markdown is affecting tasks
upstream" -- agents reading prose as instruction that was never meant to be one.

The mechanism is specific, not vague. tests/test_control_wiring.py checks for
deleted-path references over a CURATED list (LIVE_DOC_FILES, :299-307), not a
blanket docs/ glob, because records and sessions are point-in-time by design. So
roughly 100 markdown files sit outside every staleness control: they may say
anything, nothing checks them, and nothing in them marks them historical. An
agent that greps docs/ and lands on an August research note reads it as current.

Every new unsolicited document makes that worse, permanently, because nothing in
this project deletes documents on a schedule. CLAUDE.md states the cost already:
"A document that lies is worse than a missing one, because a reader cannot tell
which half to trust."

So: writing prose is now a deliberate act with a human in it, not a side effect
of finishing a task.

⚠️ THIS HOOK DOES NOT STOP YOU DOCUMENTING WORK. Three routes stay fully open:
  - EDIT an existing document. The gate is on creation, never on editing, so
    STATUS.md, CLAUDE.md and docs/decisions.md take updates freely.
    Appending an ADR to docs/decisions.md is an edit, not a new file.
  - WRITE A POINT-IN-TIME RECORD under an allowlisted directory (ALLOWED_DIRS) --
    docs/records/, docs/sessions/. That is where a review, an audit or a
    measurement belongs, and it is where the reader expects dated content.
  - ASK. If the human wants a new document somewhere else, they say so and either
    create the file or add its path below. Their asking is the solicitation.

SCOPE, deliberately narrow to avoid false positives:
  - Write, Edit and MultiEdit. Edit creates a file when `old_string` is empty, so
    gating Write alone left the gate open (found 2026-12-23).
  - Files that do NOT already exist. Rewriting an existing document is an update
    to something already solicited.
  - Prose suffixes only (CHECKED_SUFFIXES). Code, data, configs and archives are
    not what this hook is about.

NO ENV-VAR ESCAPE, deliberately. An agent can set an environment variable, which
would make this gate decorative -- the precise failure this project has recorded
three times ("A control counts only once it has been seen failing", CLAUDE.md).
The only way past is a human acting.

Add future rules by extending ALLOWED_DIRS or CHECKED_SUFFIXES only; do not touch
the scan logic (the contract invariant-hook-writer relies on).
"""
import json
import os
import sys
from pathlib import Path

# This file lives at <repo>/.claude/hooks/, so the repo root is three parents up.
# Resolved the same way tools/check.sh derives ROOT from BASH_SOURCE, and for the
# same reason: the answer must not depend on where the caller happened to be.
# In a linked worktree this correctly resolves to that worktree's root.
REPO_ROOT = Path(__file__).resolve().parent.parent.parent

# Prose. A new .py/.json/.csv/.dsp is code or data, not a document.
# Compared against a LOWERCASED suffix: `NOTES.MD` is a markdown file, and a
# case-sensitive check let it through entirely (found 2026-11-27 by an
# independent review; check_doc_naming.py had the identical hole).
CHECKED_SUFFIXES = (".md", ".txt", ".rst")


def repo_relative(file_path: str, cwd: str) -> str | None:
    """Repo-root-relative POSIX path, or None when the target is outside the repo.

    Four defects in the obvious `os.path.relpath(file_path, cwd)` made this
    necessary, all found 2026-11-27 and all reachable WITHOUT anyone trying to
    evade the hook:

      - A `cwd` that is a subdirectory made `docs/records/x.md` arrive as
        `records/x.md`, so the allowlist missed it and a legitimate record was
        BLOCKED. The gate was wrong in the direction that gets gates deleted.
      - A `cwd` elsewhere in the repo made a disallowed path arrive as an
        allowlisted-looking one.
      - A RELATIVE `file_path` was resolved against the wrong base. Claude Code
        can pass relative paths, so this was reachable in ordinary use.
      - A file named `..notes.md` tripped the old `rel.startswith("..")` test for
        "outside the repo" on its own filename.

    Resolving to an absolute path and asking the filesystem whether it is under
    the repo root answers all four, and resolves symlinks on the way, so an
    allowlisted directory that symlinks out of the tree no longer launders a
    write through it.
    """
    p = Path(file_path)
    if not p.is_absolute():
        p = Path(cwd) / p
    # strict=False: the file does not exist yet -- that is the case we gate.
    # Resolution errors must reach the fail-closed handler, not the outside-repo exemption.
    resolved = p.resolve()
    try:
        return resolved.relative_to(REPO_ROOT).as_posix()
    except ValueError:
        return None

# Where a NEW prose document is legitimate without asking first.
ALLOWED_DIRS = (
    "docs/records/",      # point-in-time: reviews, audits, measurements, snapshots
    "docs/sessions/",     # numbered session records (COLLABORATION.md)
    "registry/",          # the long stories behind typed records; `forge check` rejects strays
    "bench/results/",     # archived benchmark runs and their provenance notes
    "llm/prompts/",       # the generation prompts ARE .txt and are the product
    ".beads/",            # the beads tracker's own JSONL/markdown state (ADR-046)
    ".github/",           # issue/PR templates and workflow config
    "logs/",
    "artifacts/",
)

# Files that may be created anywhere, because a tool or convention owns the name.
ALLOWED_BASENAMES = (
    "README.md",          # a directory explaining itself is the one doc that earns its place
    "SKILL.md",           # created inside .claude/skills/<name>/ by deliberate act
    "CMakeLists.txt",     # a build file that happens to end in .txt
)

GUIDANCE = (
    "Pick whichever of these is actually true:\n"
    "\n"
    "1. THIS BELONGS IN A DOCUMENT THAT ALREADY EXISTS. Edit that instead -- the\n"
    "   gate is on creating files, not editing them:\n"
    "       STATUS.md            current state, rewritten each session\n"
    "       registry/bugs/       a defect, as a PF-NNN record (registry/README.md)\n"
    "       docs/decisions.md    an architectural decision, as a new ADR section\n"
    "       CLAUDE.md            a durable project invariant\n"
    "\n"
    "2. THIS IS A POINT-IN-TIME RECORD -- a review, an audit, a measurement. Put it\n"
    "   under an allowlisted directory:\n"
    "       " + ", ".join(ALLOWED_DIRS[:2]) + "\n"
    "\n"
    "3. THE WORK IS DONE AND YOU WERE ABOUT TO SUMMARISE IT. Say it in the reply\n"
    "   instead. A summary nobody asked for becomes a file nobody deletes, and this\n"
    "   repo already has 108 of them.\n"
    "\n"
    "4. THE HUMAN GENUINELY WANTS A NEW DOCUMENT HERE. Then they ask, and they\n"
    "   create it or add its path to ALLOWED_DIRS. Do not add the path yourself to\n"
    "   get past this -- that is the same as having no gate.\n"
    "\n"
    "Rule and rationale: this hook's docstring, and CLAUDE.md on documents that lie."
)


# Untracked session state this repo's own skills and hooks write. Absent in every
# fresh clone and worktree, so the "existing file" exemption does not cover it.
ALLOWED_PATHS = (
    ".claude/HANDOFF.md",
    ".claude/RESUME.md",
)


def main() -> int:
    payload = json.load(sys.stdin)
    if payload.get("tool_name") not in ("Write", "Edit", "MultiEdit"):
        return 0

    file_path = payload.get("tool_input", {}).get("file_path", "")
    if not isinstance(file_path, str) or not file_path:
        return 0

    if Path(file_path).suffix.lower() not in CHECKED_SUFFIXES:
        return 0

    cwd = payload.get("cwd") or os.getcwd()
    rel = repo_relative(file_path, cwd)

    # Anything outside the repo is not this project's hygiene problem -- a
    # scratchpad note or a file in the user's home is theirs to write.
    if rel is None:
        return 0

    # Only NEW files. Editing an existing document is always allowed -- that is
    # the route this hook steers you toward, so it must never block it. Tested
    # against the RESOLVED path so a relative file_path cannot dodge the check.
    if (REPO_ROOT / rel).exists():
        return 0

    if rel in ALLOWED_PATHS or any(rel.startswith(d) for d in ALLOWED_DIRS):
        return 0

    basename = os.path.basename(rel)
    if basename in ALLOWED_BASENAMES:
        return 0

    print(
        f"BLOCKED (unsolicited document): creating a new prose file at '{rel}'.\n"
        "\n"
        "This repository carries 108 tracked .md files, 25,285 lines, and ~100 of\n"
        "them sit outside every staleness control -- so nothing checks whether they\n"
        "are still true, and agents read them as current instruction. Each new\n"
        "unsolicited document makes that permanently worse.\n"
        "\n" + GUIDANCE,
        file=sys.stderr,
    )
    return 2


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:
        print(f"BLOCKED (hook error, failing closed): {exc}", file=sys.stderr)
        sys.exit(2)
