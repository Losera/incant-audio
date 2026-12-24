"""Reads the typed records in registry/ (ADR-047). `forge check` is what validates them.

A record that can't be read, or whose state nobody knows, is kept with an `error`, so that a
reader reports it instead of leaving it out. Everything else has the types that `_FACTS` says.
"""

from __future__ import annotations

import datetime
import re
import tomllib
from pathlib import Path

ADR_DIR = "registry/adr"
BUG_DIR = "registry/bugs"
CLAIM_DIR = "registry/claims"
NEXT = "registry/next.toml"

OPEN = ("open", "in-progress")
STATES = ("works", "assumed", "broken")

# What the readers rely on: a type, or the values that are allowed. Lists are optional.
_TITLED = {"title": str, "bugs": [str]}
_FACTS = {
    "bug": {"title": str, "severity": str, "status": (*OPEN, "fixed", "wontfix", "closed")},
    "claim": {"claim": str, "state": STATES, "bugs": [str]},
    "next": {"reviewed": datetime.date, "next": [_TITLED], "later": [_TITLED], "waiting": [_TITLED]},
}


def _wrong(facts: dict, kind: dict) -> str | None:
    """The first fact that a reader can't use."""
    for key, want in kind.items():
        value = facts.get(key)
        if isinstance(want, tuple):
            fine = value in want
        elif isinstance(want, list):
            fine = value is None or type(value) is list and all(_item(v, want[0]) for v in value)
        else:
            fine = type(value) is want and bool(value)
        if not fine:
            return f"`{key}` is missing or wrong"
    return None


def _item(value: object, want: type | dict) -> bool:
    if isinstance(want, dict):
        return type(value) is dict and _wrong(value, want) is None
    return type(value) is want


def _read(path: Path, kind: str | None = None) -> dict:
    try:
        text = path.read_text(encoding="utf-8")
        if path.suffix == ".md":
            opening, text, _ = re.split(r"^\+\+\+\n", text, maxsplit=2, flags=re.M)
            if opening:
                raise ValueError("text before the first +++")
        facts = tomllib.loads(text)
        if kind and (wrong := _wrong(facts, _FACTS[kind])):
            raise ValueError(wrong)
        return facts
    except (OSError, ValueError) as exc:  # bad TOML and bad UTF-8 are ValueErrors
        return {"error": f"{type(exc).__name__}: {exc}"}


def load_adrs(root: Path) -> dict[str, dict]:
    """Every decision by ID."""
    return {p.stem: _read(p) for p in sorted((root / ADR_DIR).glob("ADR-*.md"))
            if re.fullmatch(r"ADR-\d{3,}", p.stem)}


def _load(root: Path, folder: str, name: str, kind: str, others: str = "") -> dict[str, dict]:
    """Every record by its file name without the ending. Anything else in the folder is kept
    under its whole name, with an `error`: a mistyped name must not hide a record."""
    where = root / folder
    return {p.stem if re.fullmatch(name, p.name) else p.name:
            _read(p, kind) if re.fullmatch(name, p.name) else {"error": "not a record's file name"}
            for p in (sorted(where.iterdir()) if where.is_dir() else [])
            if not (others and re.fullmatch(others, p.name))}


def load_bugs(root: Path) -> dict[str, dict]:
    """Every bug by ID. The .md files hold the long stories."""
    return _load(root, BUG_DIR, r"PF-\d{3,}\.toml", "bug", others=r"PF-[\d-]+\.md")


def load_claims(root: Path) -> dict[str, dict]:
    """Every claim by file name: the broken ones first, in rank order."""
    claims = _load(root, CLAIM_DIR, r"[a-z0-9-]+\.md", "claim")

    def rank(named: tuple[str, dict]) -> tuple[int, str]:
        place = named[1].get("rank")
        return (place if isinstance(place, int) else 10**6, named[0])

    return dict(sorted(claims.items(), key=rank))


def claims_in(claims: dict[str, dict], state: str) -> dict[str, dict]:
    """The claims in one state. `unreadable` names those that are in none."""
    return {name: c for name, c in claims.items() if c.get("state") == state}


def load_next(root: Path) -> dict:
    """`reviewed`, `next`, `later` and `waiting`."""
    return _read(root / NEXT, "next")


def unreadable(root: Path) -> list[str]:
    """Every bug, claim and list of next steps that a reader can't count, one line each."""
    bugs, claims, steps = load_bugs(root), load_claims(root), load_next(root)
    found = [f"{folder}/{name if '.' in name else name + ending}: {record['error']}"
             for folder, ending, records in ((BUG_DIR, ".toml", bugs), (CLAIM_DIR, ".md", claims))
             for name, record in records.items() if "error" in record]
    found += [f"{folder}/: empty" for folder, records in ((BUG_DIR, bugs), (CLAIM_DIR, claims))
              if not records]
    if "error" in steps:
        found.append(f"{NEXT}: {steps['error']}")
    elif not steps.get("next"):
        found.append(f"{NEXT}: no next steps")
    elif extra := set(steps) - set(_FACTS["next"]):
        found.append(f"{NEXT}: nothing reads {', '.join(sorted(extra))}")
    return found
