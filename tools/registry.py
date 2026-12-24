"""Reads the typed records in registry/ (ADR-047). `forge check` is what validates them."""

from __future__ import annotations

import re
import tomllib
from pathlib import Path

ADR_DIR = "registry/adr"


def load_adrs(root: Path) -> dict[str, dict]:
    """Every decision by ID. A file that can't be read is kept, with an `error`, so that a
    reader reports it instead of leaving it out."""
    out: dict[str, dict] = {}
    for path in sorted((root / ADR_DIR).glob("ADR-*.md")):
        if not re.fullmatch(r"ADR-\d{3,}", path.stem):
            continue
        try:
            opening, facts, _ = re.split(r"^\+\+\+\n", path.read_text(encoding="utf-8"),
                                         maxsplit=2, flags=re.M)
            if opening:
                raise ValueError("text before the first +++")
            out[path.stem] = tomllib.loads(facts)
        except (OSError, ValueError) as exc:  # bad TOML and bad UTF-8 are ValueErrors
            out[path.stem] = {"error": f"{type(exc).__name__}: {exc}"}
    return out
