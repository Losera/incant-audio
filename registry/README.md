# Project records

Small typed files that code can check. Why: `adr/ADR-047.md`.

```
cargo run --manifest-path tools/forge/Cargo.toml -- check     what CI and tools/check.sh run
cargo run --manifest-path tools/forge/Cargo.toml -- render    rewrites the generated documents
```

Generated documents say so in their first line. Change the record, not the document.
Python code reads the records with `tomllib` and needs no Rust.

## Bugs: `bugs/PF-NNN.toml`

```toml
title = "Swapping in a second patch is audible in a host"   # one plain sentence
severity = "medium"           # critical, high, medium, low, or none if the product isn't at fault
status = "open"               # open, in-progress, fixed (by code), closed (by evidence), wontfix
lane = "S1 Backend"           # or S2 Prompting UX, S3 Plugin UX, S4 Testing
where = "`FaustEngine.cpp:547`"
found = 2026-08-28
closed = 2026-09-02           # optional, and only once resolved
closed_by = ["efbb5a5", "test:tests/test_x.py::test_y"]   # required for fixed and closed
note = "one short line"       # optional
detail = ["PF-073.md"]        # optional, the long story, in the same folder
```

- **To add one,** take the next free number. Records are never deleted and numbers are never reused.
- **To close one,** read the code first: a commit message that claims a fix is not evidence.
  If the fix has no commit yet, name the test that fails without it.
  The file must be in a `tests/` folder and contain that test.
- `closed_by = ["unrecorded"]` marks bugs closed before this was required. No new bug can use it.
- A detail file may cover several bugs. Its headings may state a status, and a test checks
  that they agree with the record.

## Status: `claims/NAME.md` and `next.toml`

`STATUS.md` is made from these. A claim is one sentence about the project, with its evidence:

```
+++
claim = "The plugin runs in a real DAW"
state = "works"               # works, assumed (believed, never checked) or broken
bugs = ["PF-079"]             # optional
rank = 1                      # broken only, 1 is the worst
check = "tools/check.sh audio"   # optional, a command that shows it
checked = 2026-08-28          # optional, when someone last did
+++

How we know, or what is missing.
```

- **When something changes, change its `state`.** Delete a claim only if it no longer matters.
- **A claim that `works` needs a `check` or a `checked` date,** and can't name an open bug.
- A claim that names only resolved bugs can't stay `broken` or `assumed`.
- Refer to a claim by its file name, not by its place in the list. Places move.

`next.toml` holds what comes next: exactly three `[[next]]` items, one with `evidence = true`,
then `[[later]]`, and `[[waiting]]` for what only the owner can do. Rewrite them, don't add up.
`reviewed` is the last day someone read every claim. Changing one record is not a review.

## Decisions: `adr/ADR-NNN.md`

The facts are TOML between two `+++` lines. The reasoning follows as ordinary Markdown.

```
+++
title = "Keep the prompt bar at the bottom"
status = "accepted"           # proposed, accepted, rejected or superseded
date = 2026-12-24
decided = 2026-12-25          # optional, if it was accepted or rejected later
superseded_by = ["ADR-050"]   # only when superseded
note = "one short line"       # optional

[[amendment]]                 # optional, one for each later change
date = 2026-12-30
title = "The bar grows with the text"
status = "proposed"           # leave it out once accepted
+++

**Context:** why this needs deciding.
**Decision:** what was decided.
**Reasons:** why this and not something else.
**Consequences:** what it costs and what follows from it.
```

- **`proposed` means it waits for the owner.** `/orient` lists every one, amendments too.
- **To change a decision,** add an `[[amendment]]` and a section in the text, or write a new
  decision and mark the old one superseded. Don't rewrite the old reasoning.
- State the status only in the facts, never again in the text.
