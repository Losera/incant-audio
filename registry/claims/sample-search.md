+++
claim = "Sample search via Internet Archive and Openverse, credential-free"
state = "works"
checked = 2026-09-13
+++

PF-054/PF-055
fixed 2026-08-13; upgraded to soundfetch 0.4.0 2026-09-13 (the installed 0.4.0 *build*
predated `src/soundfetch/__main__.py`, so `python -m soundfetch` — the argv PluginForge
builds — failed on it despite the matching version string; the 0.4.0 *tag*, `651b021`,
has it). Openverse added and made the sample browser's default: no credentials, unaffected
by PF-056. `SoundfetchClientTest` (32 checks) + `EditorSessionTest` scenario 38 + a live
network smoke test (`openverse search "rain"`, real result). (Freesound still 403s on a
dead key — PF-056, Waiting on you — but the failure is now legible: a non-network
`status --json` preflight distinguishes "no key configured" from "key configured but
rejected", and a 403 names Freesound instead of showing the raw message unattributed.)
