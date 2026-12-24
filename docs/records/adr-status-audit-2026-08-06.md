# Decision status audit, 2026-08-06

Moved here unchanged from the decision log on 2026-12-24.

ADR-023 and ADR-025 are recorded here as **Proposed**, but their implementation
code shipped in the same session that drafted them (`docs/sessions/008-vision-architecture.md`):

- ADR-023 (Export): `tools/export_repo.py` and `tools/export/CMakeLists.txt.j2` are
  staged for commit. The export stub is known-broken (PF-053) and gated behind
  `.claude/skills/export/SKILL.md` refusal, but the code exists.
- ADR-025 (Dev-cockpit): `dev-cockpit/server.py` and `dev-cockpit/static/index.html`
  are staged. The cockpit state export was gated (off by default) by the same session,
  but the server code ships.

The Status field of both remains **Proposed** pending human review. The decision to
ship code before ratifying the ADR is itself a decision that should be acknowledged
or reversed, not silently corrected.

- **ADR-011 — Amendment (2026-08-06)** (`refine_mode` / surgical Add vs contextual
  Redo, above) is the same pattern one more time: `host/Source/PromptPanel.{h,cpp}`,
  `PluginEditor.{h,cpp}`, `llm/generate.py`, and both test suites are all staged for
  commit, verified green (`tools/check.sh full`, `EditorSessionTest` 213/213), while
  the amendment's own Status field reads Proposed. Same acknowledgement, not silent
  correction.
