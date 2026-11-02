# ML + generated DSP: what was measured, 2026-11-02

**Point-in-time record. Not maintained.** Every number here was produced this session on
`task/sig-check-and-diversity` (off `origin/main` @ `8fc3fcd`), at $0 — no paid provider
call was made. Where a claim is an inference rather than a measurement it says so.

Context: a research question about using ML to make generated plugins more reliable,
specifically by analysing waveforms and comparing them against known examples. The
conclusion of the research pass was that the leverage is in **measurement, not model
capability** — which is this project's own prior finding
(`docs/research/R4-training-our-own-model.md:69-74`). This record is what happened when the
two cheapest measurement ideas were actually run.

---

## 1. `bench/sig_check.py` — static structural checks (built, landed)

Three detectors over `faust -norm1` output (pipe in, stdout out, no temp files, ~70 ms):
`huge_constant_gain`, `unbounded_db_gain`, `select2_clamp_direction`. See the module
docstring for mechanism; see commit `4ccdc2a` for the code.

**Verification**
- self-test **ALL PASS 10/10** — the two PF-079 fixtures are *imported* from
  `render_oracle._SELF_TEST`, not copied, so both checkers are held to the same patches.
- **7 mutations all go red**: gain bound raised above 2.69e36; each detector disabled in
  turn; the cone-wide revert; the clamp guard forced both True and False.
- 27 tests, **23 needing no Faust toolchain** (CI deliberately has none).
- **Zero findings** across all 30+ committed `.dsp` files and 20 distinct
  locally-generated programs.

**Against real generated code — 336 distinct programs from the committed efficacy
archives: 8 flagged, and all 8 in `dynamics`.** That is the same category PF-079
independently measures as weakest (groq 12/19 = 63%, ollama 14/21 = 67% render-safe),
reached by a static check that renders no audio. Both `select2_clamp_direction` hits are on
`dynamics-02`, the limiter — PF-079's own mechanism 2. `dynamics-04` and `dynamics-05` are
flagged at L4, L3 *and* L2, matching PF-079's "same failure signature across models and
tiers" pattern.

**Scored as a predictor of render failure, over all 74 dynamics programs:**

| | |
|---|---|
| precision | **4/8 = 50%** |
| recall | **4/17 = 24%** |
| confusion | TP=4 FP=4 FN=13 TN=35 (18 unrenderable) |

**It is not a general render-failure predictor, and must not be presented as one.** Two
caveats on that framing, both real and both checkable:

- The 13 misses are mostly `silent` (6) and `nan_inf` (2) — classes it has no detector for
  and never claimed. Scoring it against the whole broken population measures it against a
  remit it does not have.
- All 4 false positives are `unbounded_db_gain` on patches that render safe **at default
  parameter values**, which is precisely the parameter-independence case the module exists
  for: `measure()` renders at defaults only (`docs/research/R3-perceptual-oracle.md` §6 —
  *"A patch whose cutoff knob does nothing scores identically to one that works"*). Whether
  those four break at a parameter extreme is the deciding test; it was run this session and
  its result is recorded in the change report / handoff rather than pre-empted here.

## 2. S0 — does drawing K candidates buy anything? (measured; result reverses the plan)

The gating question before building best-of-N candidate ranking. Archives and full detail:
`bench/results/diversity_probe{,_dyn}/.PROVENANCE.md`.

**Q1 — do K draws differ? Only above temperature 0.**

| Temperature | Effects producing >1 distinct program |
|---|---|
| 0.0 (the pinned confound control) | **0 of 12** |
| 0.7 | **4 of 6** main subset; **2 of 3** dynamics |

The 0-of-12 is the control working, measured on the committed
`bench/results/generation_lane/rep{1,2,3}.json`. It is also why best-of-N was
*unmeasurable* until this session added `--temperature` to `run_efficacy_study.py` (default
left at 0.0; a test now pins that).

**Q2 — 0 of 9 effects produced more than one distinct render verdict.**

**Q3 — INCONCLUSIVE, not negative.** Every judgeable effect in both probes was **already
render-safe on draw 1** — including **15/15 in `dynamics`**. A rescue requires a broken
first draw; the sample contains **zero** instances of the failure mode best-of-N targets.

**The finding that matters: the local model is too reliable on these prompts to exhibit the
defect, so the payoff cannot be measured locally at all.** Consistent with PF-079's own
ollama-75-95% vs groq-56-68%. Best-of-N needs diverse draws *and* a broken first draw;
locally the first holds and the second does not. The 26 compiled-but-broken patches PF-079
found were on **groq**.

**Consequence — this reverses the plan's own recommendation.** The plan concluded best-of-N
was "forced local by arithmetic" (groq's free tier is ~57 generations/day per ADR-039, so
K=3 is ~19/day, while ollama has no quota). That reasoning is sound about *cost* and wrong
about *validity*: a measurement on local output measures the wrong population. A1 has to
run on the shipping provider, which needs explicit spend authorization. Groq's draw
diversity is itself still unmeasured — PF-031's 4.0% spread between identical runs suggests
server-side nondeterminism supplies it free even at temperature 0, but that is an inference,
and it is cheap to check first.

## 3. Two incidental findings from the grid halt

All five main-probe draws stopped at the **same** cell, deterministically.

1. **Local `qwen2.5-coder:7b-16k` cannot generate `time-based-02` (ping-pong delay) within
   the budget at all.** 5/5: `terminal_reason: timeout`, `provider_wall_s: 140.02` —
   exactly the full budget — `BudgetExhausted: ... ReadTimeout`, and **zero bytes** of
   output. A hardware-envelope data point of the kind ADR-040 asks for, obtained for $0.
2. **A local timeout halts the whole grid as though it were a cloud rate limit.**
   `bench/run_efficacy_study.py:326` breaks on `{rate_limited, timeout, transport_error}`
   to avoid "spending the same exhausted quota on every remaining cell" — correct for groq,
   but `ollama` has `env_var=None` and "can never be billing blocked"
   (`llm/providers.py:522-523`), so there is no quota to conserve and the break silently
   costs the remaining 6 cells. **Recorded, not fixed:** that control flow also governs the
   cloud path and wants its own review.

## 4. Toolchain drift, corrected

`CLAUDE.md` said **Faust 2.85.9**; `faust --version` reports **2.88.0** — three upgrades
late, exactly the silent drift that section warns about. Corrected in `4ccdc2a`.

The prompt stdlib blocks are still stamped 2.85.9 and now lag by a minor. **Recorded, not
fixed**, because `tools/gen_stdlib_block.py --check` was re-run against 2.88.0 and passes —
*"OK — 62 entries across 2 profiles"*, all resolving — so no regen is forced, and
regenerating three shipping prompt files is Tier 2 work wanting its own session and its own
efficacy measurement.

Two flags also changed meaning in this bump, and the old spellings appear in earlier notes:
`-sig` now means *"print the program's static signature"*; the signal-graph dot output is
**`-sg`**.

## 5. What this session did NOT establish

- Whether best-of-N improves render-safety on the shipping provider. Unmeasured, and the
  only population where it could be.
- `sig_check`'s real-world value as anything other than a `dynamics` smoke alarm. Its one
  differentiating claim — parameter independence — rests on the extreme-parameter test.
- Anything about whether a generated plugin *sounds* like what was asked for. Untouched, and
  still has no instrument (COLLABORATION.md §1).
