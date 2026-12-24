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
  *"A patch whose cutoff knob does nothing scores identically to one that works"*).

**The deciding test, run this session: 1 of those 4 is not a false positive at all.** Each
flagged-but-default-safe patch had its threshold-like controls (matched on
`thresh|level|floor|gate`) rewritten to their declared min and max and re-rendered:

| patch | threshold → min | threshold → max |
|---|---|---|
| `dynamics-04` L4 | safe, −0.0 dB | safe, +16.8 dB |
| **`dynamics-05` L3** | **BROKEN — `runaway_gain,peak,dc_offset`, +523.7 dB** | safe, +0.0 dB |
| `dynamics-04` L4 (2nd) | safe, −0.0 dB | safe, −0.1 dB |
| `dynamics-04` L2 | safe, −0.0 dB | safe, +16.8 dB |

**`dynamics-05`/L3 is a real latent defect that the render oracle structurally cannot
find** — it renders clean at defaults and goes to **+523.7 dB** with its threshold at the
bottom of its own declared range. That is an existence proof for the parameter-independence
claim, demonstrated rather than argued, and it is the one thing `sig_check` does that no
existing instrument in this repo can do.

Corrected precision counting that patch as a true positive: **5/8 = 62%**. Still modest, and
the yield of the parameter-independence case specifically is **1 in 74** dynamics programs
scanned — low.

**Lower bound, not a final number.** The sweep moved only threshold-like controls, only to
their individual extremes, one at a time. `ratio`, makeup gain, and parameter *combinations*
were not swept, so the three patches that stayed clean are "clean under this sweep", not
proven safe. A fuller sweep can only move the number up.

## 2. S0 — does drawing K candidates buy anything? (measured; result reverses the plan)

The gating question before building best-of-N candidate ranking. Archives and full detail:
`bench/results/diversity_probe{,_dyn}/.PROVENANCE.md`.

**Q1 — do K draws differ? Only above temperature 0.**

| Temperature | Effects producing >1 distinct program |
|---|---|
| 0.0 (the pinned confound control) | **1 of 12** (`generative-02`) |
| 0.7 | **4 of 6** main subset; **2 of 3** dynamics |

The 1-of-12 is the control mostly working, measured on the committed
`bench/results/generation_lane/rep{1,2,3}.json`. It is also why best-of-N was all but
*unmeasurable* until this session added `--temperature` to `run_efficacy_study.py` (default
left at 0.0; a test now pins that).

**Q2 — 0 of 8 judgeable effects produced more than one distinct render verdict.** The ninth,
`time-based-02`, produced no program to judge.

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

1. **At temperature 0.7, local `qwen2.5-coder:7b-16k` timed out on `time-based-02`
   (ping-pong delay) in 5/5 draws**: `terminal_reason: timeout`, `provider_wall_s: 140.02`
   (the full budget), `BudgetExhausted: ... ReadTimeout`, and **zero bytes** of output.
   This is not a hardware limit: at temperature 0 the same model compiled the same cell in
   all three `generation_lane` reps, in about 33-35 s. The cause is unknown.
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

- That "no findings" means a patch is safe. `sig_check` misses an expander written with
  `max(0, threshold-level)`, which is the same function as one it flags. Its docstring
  lists the known misses.

- Whether best-of-N improves render-safety on the shipping provider. Unmeasured, and the
  only population where it could be.
- `sig_check`'s real-world value beyond a `dynamics` smoke alarm plus one demonstrated
  latent defect. Its differentiating claim is now evidenced (`dynamics-05`/L3, +523.7 dB at
  threshold-min, invisible to the oracle) but the yield is 1 in 74. Whether that rate
  justifies the module long-term needs a wider parameter sweep, not more argument.
- Whether `dynamics-05`/L3 should be filed as a defect in its own right. It is a *generated*
  patch from an archive, not shipping code, so there is nothing to fix in the repo — but the
  **prompt** that produced it has since changed: PF-079's prompt fix landed in `ff7ec5b`.
  This patch predates that fix, so it is evidence for it, and arguably the first piece that
  the compile gate *and* the render oracle both missed.
- Anything about whether a generated plugin *sounds* like what was asked for. Untouched, and
  still has no instrument (COLLABORATION.md §1).
