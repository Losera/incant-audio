+++
claim = "The grid also ran end to end on `groq` / `openai/gpt-oss-120b`"
state = "works"
checked = 2026-09-08
+++

— the shipping-tier
model. All 125 cells generated code (started 2026-08-31, completed 2026-09-07); committed
on branch `task/efficacy-groq-125` (`efficacy_groq_20260831.json`, 125 cells: 114
compiled, 9 compile_failed, 2 rate_limited). Re-scored 2026-09-08 with
`bench/score_efficacy.py` ($0, no quota, no `--judge`): retry-corrected compile **L4 23/25
(92%) · L3 24/25 (96%) · L2 24/25 (96%) · L1 21/25 (84%) · L0 22/25 (88%)**. Not a
monotonic tier gradient — L2–L4 are flat and L1 is a trough. First-try tells the story:
L2/L3/L4 all 84%, **L1 collapses to 48%**, L0 recovers to 72%. The L1 tier is "sensory
metaphor only, no effect or parameter names"; L0 is "named artist/gear reference" — a
specific device name (`SSL console fader`, `LA-2A`) is more actionable to the model than
an abstract metaphor. L1's failures are semantic, not syntactic (error-class tagging:
SEMANTIC 9 / SYNTAX 4 at L1, vs 2–4 elsewhere). Orthogonally, the `dynamics` category is
weak at *every* tier (first-try 20–60%) — largely a `routing_arity` mechanism now
diagnosed and partly mitigated (`evidenced-generation-defect.md`; prompt fix PR #75, single re-run 2026-09-09).
Caveat: n=1 per cell (PF-031's ≥3-run bar unmet), unjudged, and `dynamics-03`/L1's 3rd
corrective attempt was cut off by a rate limit and recorded as a failure — so
retry-corrected is a lower bound, understated by at most 1/125 (inside L1).
