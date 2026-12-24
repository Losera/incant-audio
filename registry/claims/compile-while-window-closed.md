+++
claim = "A compile finishing while the editor window is closed is silently dropped"
state = "broken"
rank = 12
bugs = ["PF-083"]
+++

`~PluginForgeEditor` never clears
`processor.onFaustCompileSuccess`/`onFaustCompileFailure`/`onUiStyleChanged` — the
`SafePointer` null check makes the stale callback a no-op rather than a crash, but the
result is never replayed when a new editor later appears. Same root cause as the fixed
PF-082, different trigger. **The destructor now clears all three** (#103, merged
2026-10-20; `EditorSessionTest` scenario 59). The row stays open because no test finishes a
compile while the editor is closed and then checks what a reopened editor shows.
