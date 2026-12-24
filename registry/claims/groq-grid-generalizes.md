+++
claim = "The groq 125-cell efficacy grid answers the tier-gradient question but not the generalization one — n≥3 per cell is still owed"
state = "assumed"
bugs = ["PF-087"]
+++

PF-031 set the rule and is closed. The grid
closed PF-011 at n=1 (2026-09-08): the groq / `openai/gpt-oss-120b` grid completed all
125 cells and was scored ($0). Result in `efficacy-grid-groq.md`: no monotonic tier gradient
(L2–L4 flat ~84% first-try), a sharp L1 metaphor-only trough (48%), and a
category-level dynamics weakness at every tier. The `--resume` next-action that stood
here for a week was a no-op — `prepare_resume` (`bench/run_efficacy_study.py:329`)
keeps every record that carries `code`, and all 125 did; the grid was already
generated, just uncommitted.
But `system_prompt.txt` changed after that grid was measured — the tape-flanger
few-shot became a `co.compressor_stereo` few-shot and the `routing_arity` retry hint
was added (`evidenced-generation-defect.md`) — so `efficacy_groq_20260831.json`'s dynamics numbers are the
*pre-fix* baseline. A fresh single run of the 25 dynamics cells on the fixed prompt
landed 2026-09-09 (`efficacy_groq_dynamics_postfix_20260909.json`, committed; see
that file for the result), but that is n=1 on one category, not the n≥3/125-cell bar
PF-031 sets. The other four categories in `efficacy_groq_20260831.json` are unaffected
by the prompt edit and still current, also at n=1. A judged fidelity pass (`--judge`
spends quota, `judge-spends-quota.md`) is also still owed.
*Registry note:* `docs/BUGS.md`'s PF-011 row disagreed with this section until
2026-09-24 — it read `open` under its original, narrower 2026-07-23 framing
("Efficacy pilot generalizes to nothing, N=50, 1 model, 2/5 categories"), superseded by
the 125-cell grid above. `docs/BUGS.md`'s own preamble says to "believe neither, read
the code" when the two disagree; reconciled 2026-09-24, flipped `open`→`closed` (a
status legalized the same day as this reformat — see `docs/BUGS.md`'s Conventions),
citing this paragraph and the 2026-09-08 close date.
