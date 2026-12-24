+++
claim = "One generation defect is evidenced; the rest is sampling"
state = "broken"
rank = 3
bugs = ["PF-024"]
+++

Karplus-Strong's `recursion_cycle` fails to compile across every archive and the one
tier that compiles renders +79.6 dB runaway; the sidechain compressor fails every run with a
*different* error. `routing_arity` is now PF-024's dominant first-attempt failure class
(22/44 error strings on the 125-cell grid).
**Diagnosed 2026-09-08** (full trace: the session log / PR): the dynamics category's
`routing_arity` failures (10/25 cells) are one mechanism — the model passes the audio
signal as a trailing `_` argument to a stdlib effect (`co.compressor_stereo(r,t,a,rl,_,_)`,
`ef.gate_stereo(...,_,_)`), which is a hard arity error because the library function
reuses `x,y` internally. `misceffects.lib:182`, `compressors.lib:1002`. **Mitigation
landed** (PR #75, `a778853`): a dynamics few-shot replaced the tape-flanger few-shot in
`system_prompt.txt`, the "renders SILENCE" claim on the gate rule was corrected to "hard
arity error", and `error_classes.ROUTING_ARITY` got a `RETRY_HINT` (was raw stderr only;
`dynamics-01`/L4 and `dynamics-03`/L4 each repeated the identical error on all 3 attempts).
**Verified 2026-09-09, n=1, single re-run of all 25 dynamics cells on the fixed prompt**
(`bench/results/efficacy/efficacy_groq_dynamics_postfix_20260909.json`):
*the targeted pattern is gone* — `co./ef. X_stereo(...,_,_)` in generated code **8/25 → 0/25**,
`routing_arity` first-attempt errors **10/25 → 4/25**. `dynamics-03`/L4 (baseline
`compile_failed`, the flagship) is now a first-try pass with the correct idiom. *Net
compile rate barely moved* — first-try **8/25 → 9/25**, retry-corrected **16/22 → 17/22**
on the 22 cells not cut short by groq's TPM limit — because failures partly rotated into
`syntax` errors (6→9): the model now calls the compressor correctly but botches makeup
gain (`: *makeup`, prefix-op) and other adjacent things the fix does not target. Honest
read: the fix does what it was built to do; dynamics has multiple independent failure
modes and this closed one. n=1 keeps it short of a verdict (PF-031 wants ≥3).
**A second, independent PF-024 sub-pattern was targeted 2026-09-15** (`fix/pf024-named-mono-routing`,
PR #89): a named mono Faust definition fed into a stereo chain. Mixed free-tier result —
2/5 cells clearly fixed, 1 ambiguous, 1 shifted to a different error, 1 unchanged. Like
the dynamics mitigation, this is a real but partial result; groq (the shipping model) is
not yet measured.
