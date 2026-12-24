"""Reads the typed records in registry/ (ADR-047). `forge check` is what validates them.

A record that can't be read is kept, with an `error`, so that a reader reports it instead of
leaving it out.
"""

from __future__ import annotations

import re
import tomllib
from pathlib import Path

ADR_DIR = "registry/adr"
BUG_DIR = "registry/bugs"
CLAIM_DIR = "registry/claims"
NEXT = "registry/next.toml"

OPEN = ("open", "in-progress")
STATES = ("works", "assumed", "broken")


def _read(path: Path, facts_only: bool = False) -> dict:
    try:
        text = path.read_text(encoding="utf-8")
        if not facts_only:
            opening, text, _ = re.split(r"^\+\+\+\n", text, maxsplit=2, flags=re.M)
            if opening:
                raise ValueError("text before the first +++")
        return tomllib.loads(text)
    except (OSError, ValueError) as exc:  # bad TOML and bad UTF-8 are ValueErrors
        return {"error": f"{type(exc).__name__}: {exc}"}


def load_adrs(root: Path) -> dict[str, dict]:
    """Every decision by ID."""
    return {p.stem: _read(p) for p in sorted((root / ADR_DIR).glob("ADR-*.md"))
            if re.fullmatch(r"ADR-\d{3,}", p.stem)}


def load_bugs(root: Path) -> dict[str, dict]:
    """Every bug by ID."""
    return {p.stem: _read(p, facts_only=True) for p in sorted((root / BUG_DIR).glob("PF-*.toml"))
            if re.fullmatch(r"PF-\d{3,}", p.stem)}


def load_claims(root: Path) -> dict[str, dict]:
    """Every claim by file name: the broken ones first, in rank order."""
    claims = {p.stem: _read(p) for p in (root / CLAIM_DIR).glob("*.md")}

    def rank(named: tuple[str, dict]) -> tuple[int, str]:
        place = named[1].get("rank")
        return (place if isinstance(place, int) else 10**6, named[0])

    return dict(sorted(claims.items(), key=rank))


def claims_in(claims: dict[str, dict], state: str) -> dict[str, dict]:
    """The claims in one state. `unreadable` names those that are in none."""
    return {name: c for name, c in claims.items() if c.get("state") == state and c.get("claim")}


def load_next(root: Path) -> dict:
    """`reviewed`, `next`, `later` and `waiting`."""
    return _read(root / NEXT, facts_only=True)


def unreadable(root: Path) -> list[str]:
    """What no reader of the status can count, one line each."""
    claims = load_claims(root)
    known = {name for state in STATES for name in claims_in(claims, state)}
    found = [f"{CLAIM_DIR}/{name}.md: {c.get('error', 'no claim, or no known state')}"
             for name, c in claims.items() if name not in known]
    if not claims:
        found.append(f"{CLAIM_DIR}/: no claims")
    steps = load_next(root)
    if "error" in steps:
        found.append(f"{NEXT}: {steps['error']}")
    elif not steps.get("next"):
        found.append(f"{NEXT}: no next steps")
    return found
