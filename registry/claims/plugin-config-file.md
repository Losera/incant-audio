+++
claim = "ADR-032 v1: the plugin reads and writes its own config file"
state = "works"
checked = 2026-09-01
+++

Backend PR #42, picker
PR #43 — both landed 2026-08-31. `host/Source/PluginConfig.h` (header-only) reads/writes
`~/.config/pluginforge/config.json` (`$XDG_CONFIG_HOME`-aware); `resolveGenerateScript()`
consults `generate_script_path` **between** the parent-dir walk and the XDG step (the
PF-071 ordering fix) and reports which of the four steps won; `PromptPanel` has a
**provider ComboBox + free-text model field** (a third control row, `Chrome::promptH`
220→254) that writes `active_provider`/`active_model` on change (load-modify-write) and
puts them in the request JSON, omitting the keys when unset so `generate.py`'s
`DEFAULT_PROVIDER` still applies; the status-line tooltip names the resolved runtime;
`SoundfetchClient` honours `soundfetch_interpreter_path`. **No Python change**
(`llm/generate.py:507-510`). Verified: `check.sh full` all green; `EditorSessionTest`
scenarios 43 + 44 (config present/absent/malformed; picker seeds/writes/round-trips;
anthropic still carries through) 365/0; `PromptPanelPathResolutionTest` +8 cases.
**Config half verified live 2026-09-01:** a human generated "a haunting reverb" in a
launcher-started REAPER against the installed VST3, resolving `generate.py` through a
`~/.config/pluginforge/config.json` — but that config was **hand-written** that day
(provider `groq` over `httpx`, key from `PluginForge/.env`). **Install-layout half now
landed** — PR #45 (`ee11db6`, 2026-09-01): `tools/install_release.sh` builds a dedicated
venv from `requirements.txt`, seeds `.env` from the example, and writes a **merged**
`config.json` with `generate_script_path` + `python_path`; `PluginConfig` gained an
additive `python_path` field, `PromptPanel` gained `resolvePythonExe()`
(env `PLUGINFORGE_PYTHON` → config `python_path` if it names an existing file → `python3`)
and a **"Paths…" callout** that writes both runtime paths so nobody hand-edits JSON.
Verified: `check.sh full` all green from a clean build (full C++ build, TSan,
`EditorSessionTest` 372/0 incl. scenario 48, `PromptPanelThreadingTest`);
`test_release_packaging` covers the merge, the picker-key preservation, and the
no-`venv` fallback. **Clean-machine rehearsal PASSED 2026-09-01** —
`package_release.sh` → tarball → `install.sh` into a scratch `HOME` → REAPER started
against it with **no `PLUGINFORGE_*` and no `config.json` hand-edit** → the human
generated a working effect, provider `ollama` (the seeded default; local, zero
credentials), runtime resolved through the installed `config.json` + venv. PF-065 and
PF-071 close on this. The `google-genai` follow-up (PR #46, `52903d5`, merged 2026-09-01)
synced the shipped `requirements.txt` to `bench/requirements.txt` so the seeded `gemini`
default runs on a clean install — PF-077 closed. Deferred: in-plugin API-key entry (v2).
