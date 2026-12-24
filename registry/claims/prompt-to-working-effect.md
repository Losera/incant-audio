+++
claim = "NL prompt → Faust → LLVM JIT → VST3 + Standalone, generating a working effect"
state = "works"
check = "tools/check.sh audio"
+++

*(Corrected 2026-10-18 — this said "VST3/AU"; `host/CMakeLists.txt:70,149` is
`FORMATS VST3 Standalone`, and AU is an explicit non-goal, not a shipped target.)*
Verified by ear first 2026-07-22; many patches since. The render oracle
(`bench/render_oracle.py`, $0) proves no NaN / silence / DC / runaway over the corpus on
every `check.sh audio`.
