"""A bug's record and its long story must agree on whether it is fixed.

The record is registry/bugs/PF-NNN.toml.
The story is a .md file beside it, whose headings often state a status of their own, such
as "*(open, found 2026-07-28)*". They have disagreed before: PF-029 and PF-031 were fixed
while their headings said open.

Only "resolved" against "unresolved" is compared, because stories are looser with words
than records. A heading that states no status is skipped. `forge check` covers everything
about the records themselves.
"""
import re
import sys
from pathlib import Path

import pytest

REPO = Path(__file__).resolve().parent.parent
STORIES = REPO / "registry" / "bugs"

sys.path.insert(0, str(REPO / "tools"))
import registry as records  # noqa: E402  (tools/registry.py)

RESOLVED = "resolved"
UNRESOLVED = "unresolved"

_BUCKET_OF_STATUS = {
    "fixed": RESOLVED,
    "wontfix": RESOLVED,
    "closed": RESOLVED,
    "open": UNRESOLVED,
    "in-progress": UNRESOLVED,
}

# Detail-section headers: "### PF-029 -- the local ladder ... *(open, found 2026-07-28)*"
# May cite more than one ID ("### PF-037 / PF-038 / PF-039 -- ...").
_DETAIL_HEADER_RE = re.compile(r"^###\s+(?P<body>.*PF-\d{3,}.*)$")
_PF_ID_RE = re.compile(r"PF-\d{3,}")

# Trailing italic parenthetical, e.g. "*(fixed 2026-07-28)*" or
# "*(diagnosed 2026-07-28, not fixed)*". Tolerant: allows trailing whitespace only.
_TRAILING_PAREN_RE = re.compile(r"\*\(([^()]*)\)\*\s*$")

# Inline "-- CLOSED <date>" / "-- FIXED <date>" right after the em dash, used by
# PF-012's second detail section instead of a parenthetical.
_INLINE_STATUS_RE = re.compile(
    r"[—–-]\s*(CLOSED|FIXED|OPEN)\b", re.IGNORECASE
)


def classify_detail_status(header_text: str) -> str | None:
    """Classify a detail-section header's stated status into a bucket, or None.

    Returns "resolved", "unresolved", or None if the header does not clearly state a
    status (per the task's instruction: skip rather than guess).
    """
    m = _TRAILING_PAREN_RE.search(header_text)
    status_text = None
    if m:
        status_text = m.group(1)
    else:
        m2 = _INLINE_STATUS_RE.search(header_text)
        if m2:
            status_text = m2.group(1)
    if status_text is None:
        return None

    t = status_text.lower()

    if "superseded" in t:
        # Explicitly points elsewhere ("see above") rather than stating a status of
        # its own -- not classifiable, skip.
        return None
    if "not fixed" in t:
        return UNRESOLVED
    if "wontfix" in t or "won't fix" in t:
        return RESOLVED
    if "fixed" in t or "closed" in t:
        return RESOLVED
    if "in-progress" in t or "in progress" in t:
        return UNRESOLVED
    if "open" in t:
        return UNRESOLVED
    return None


def parse_detail_sections(text: str) -> list[tuple[str, str, str | None]]:
    """Return [(PF-ID, header_line, bucket_or_None), ...] for every detail section.

    A header naming multiple IDs (e.g. "PF-037 / PF-038 / PF-039") yields one tuple
    per ID, all sharing that header's classification.
    """
    out = []
    for line in text.splitlines():
        m = _DETAIL_HEADER_RE.match(line.strip())
        if not m:
            continue
        header = line.strip()
        ids = _PF_ID_RE.findall(header)
        bucket = classify_detail_status(header)
        for pf_id in ids:
            out.append((pf_id, header, bucket))
    return out


@pytest.fixture(scope="module")
def registry() -> dict[str, str]:
    found = {pf_id: bug["status"] for pf_id, bug in records.load_bugs(REPO).items()}
    assert len(found) > 40, "registry/bugs/ lost records, so the checks below compare nothing"
    return found


@pytest.fixture(scope="module")
def details() -> list[tuple[str, str, str | None]]:
    d = [found for story in sorted(STORIES.glob("*.md"))
         for found in parse_detail_sections(story.read_text(encoding="utf-8"))]
    assert len(d) > 10, (
        f"only parsed {len(d)} detail-section headers -- _DETAIL_HEADER_RE probably "
        "no longer matches the '### PF-NNN' headings in registry/bugs/*.md"
    )
    return d


class TestDetailHeaderClassifier:
    """Direct unit tests of the classifier against verbatim header strings recorded
    from docs/BUGS.md, independent of the file's current content."""

    def test_open_found_is_unresolved(self):
        header = (
            "### PF-029 — the local ladder does not run the tests CI runs. "
            "*(open, found 2026-07-28)*"
        )
        assert classify_detail_status(header) == UNRESOLVED

    def test_fixed_with_date_is_resolved(self):
        header = "### PF-009 / PF-010 — the prompt is measured again. *(fixed 2026-07-28)*"
        assert classify_detail_status(header) == RESOLVED

    def test_fixed_with_commit_hash_is_resolved(self):
        header = (
            "### PF-005 — Editor exposes only 8 of 64 parameters. "
            "*(fixed `2e129cd`, 2026-07-23)*"
        )
        assert classify_detail_status(header) == RESOLVED

    def test_diagnosed_not_fixed_is_unresolved(self):
        header = "### PF-032 — Two compiling patches render silent. *(diagnosed 2026-07-28, not fixed)*"
        assert classify_detail_status(header) == UNRESOLVED

    def test_inline_closed_is_resolved(self):
        header = "### PF-012 — CLOSED 2026-07-30. The comparison exists, and it found a prompt defect."
        assert classify_detail_status(header) == RESOLVED

    def test_superseded_is_unclassifiable(self):
        header = (
            "### PF-012 — a cross-model comparison was attempted and got 80% "
            "of the way. *(superseded, see above)*"
        )
        assert classify_detail_status(header) is None

    def test_no_status_at_all_is_unclassifiable(self):
        header = "### PF-013 — Semantic fidelity is unmeasured."
        assert classify_detail_status(header) is None


class TestRegistryAgreesWithDetailSections:
    def test_every_detail_section_agrees_with_its_registry_row(self, registry, details):
        mismatches = []
        for pf_id, header, bucket in details:
            if bucket is None:
                continue  # header doesn't clearly state a status -- not our job to guess
            reg_status = registry.get(pf_id)
            if reg_status is None:
                continue  # detail section for an ID with no registry row -- not this test's concern
            reg_bucket = _BUCKET_OF_STATUS[reg_status]
            if reg_bucket != bucket:
                mismatches.append(
                    f"{pf_id}: registry status={reg_status!r} ({reg_bucket}) but "
                    f"detail header says {bucket} -- header: {header!r}"
                )

        assert not mismatches, (
            "registry/bugs/ records and the headings of their stories disagree for "
            f"{len(mismatches)} ID(s):\n" + "\n".join(mismatches)
        )
