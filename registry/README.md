# Project records

One small TOML file per fact, so code can check them. Why: ADR-047 in `docs/decisions.md`.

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
