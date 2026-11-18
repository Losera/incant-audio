# PF-081 landed, and what the local lane actually costs — 2026-11-18

Point-in-time record. Two things measured this session: that the corrective retry now
carries the failing program on the real provider path, and that the local generation lane
is an order of magnitude slower than the figure the repo quotes for it.

Companion to `docs/records/pf079-prompt-fix-landed-2026-10-20.md`, which is the shape this
follows. Branch `fix/pf081-retry-sees-source` @ `a4678fd`, off `origin/main` @ `8fc3fcd`.

## 1. What landed

`llm/generate.py` now folds the previous attempt's program into a corrective retry under a
new `_REPAIR_PREAMBLE`, in both retry loops, budget-guarded by the refine path's own
`providers.preflight_prior_source`. Full rationale is in the commit message and in
`INTERFACE.md`'s new failure-mode entry. ADR-043 step 1.

Eight red-then-green unit cases in `tests/test_generate_unit.py`, including the negative
halves. `tools/check.sh fast`: green, exit 0.

## 2. Live proof on the real provider — it works, and it did not rescue this patch

One real run, local `ollama` / `qwen2.5-coder:7b-16k`, $0, prompt *"a brick-wall limiter
for mastering with a threshold control"* — deliberately one of PF-079's two root-caused
shapes. Payloads captured at `generate._call_api`, the single provider-agnostic dispatch
point (`llm/generate.py:273`), so what is recorded is what the model received.

| Attempt | Payload | Repair framing | Carries the previous program |
| --- | --- | --- | --- |
| 1 | 59 chars | no | n/a |
| 2 | 1,729 chars | **yes** | **yes** |
| 3 | 1,791 chars | **yes** | **yes** |

Before this change every one of those three payloads would have been the 59-character
prompt plus stderr. The mechanism is confirmed end to end, on the real provider, not only
against mocks.

**It did not produce a valid program.** All three attempts failed, with three *different*
arity errors — sequential-composition mismatch, then a second sequential mismatch, then a
recursive-composition mismatch. Two readings, and the honest one is the second:

- Weakly encouraging: the errors *rotated* rather than repeating. The motivating evidence
  for PF-081 (`llm/generate.py:183-186`) was "a simple reverb" failing the **identical**
  delay-range error three times running. Here the model visibly edits in response to what
  it is shown.
- **What this is not: a measurement.** n=1, on a 7B local model, on one prompt. It
  establishes that the context arrives. It says nothing about whether repair *success*
  improves, and the rotation reading is a qualitative impression, not a result.

## 3. The local lane's real cost, measured

`tools/generation_lane.py`'s docstring has said since 2026-10-20 that a run "measured
~10s/generation here, so the whole lane finishes in minutes, not days." **That figure does
not hold when the model does not fit the GPU, and right now it does not fit.**

| Quantity | Measured 2026-11-18 |
| --- | --- |
| GPU | RTX A2000 Laptop, **4096 MiB** total |
| `ollama ps` for `qwen2.5-coder:7b-16k` | 3.6 GB resident, **24%/76% CPU/GPU split**, 16384 context |
| Output generation | **4.6 tokens/second** (150 tokens in 34.6 s, against the real `system_prompt.txt`) |
| Prompt evaluation | fine — 3,734 tokens in 1.3 s (~2,800 tok/s) |
| One `--dry-run` cell | exhausted `_DEFAULT_GENERATION_BUDGET_S` (140 s), compiled **0/1** |

A Faust program is roughly 200–400 output tokens, so **one generation is 45–90 s and a cell
with retries is 140–270 s**. The consequence for planning: a `dynamics` × 5 tiers × n=3 run
is ~25 cells × 3 reps ≈ **2–3 hours per arm**, not the ~20 minutes the stale figure implies.

Two things follow, and neither is a model result:

1. **A budget-exhausted cell is an environment result.** The 0/1 above measures this box's
   GPU headroom, not the prompt or the model. Scoring such a cell as a generation failure
   would be a confound, and `score_efficacy_render.py`'s censoring rule already excludes
   rate-limited records for the same reason — this is the local analogue.
2. **Prompt-size growth is cheap here; output length is not.** PF-081 adds ~1,700 chars of
   prompt on a retry, which at ~2,800 tok/s costs well under a second. The fix does not
   meaningfully slow the lane.

The docstring is corrected in this commit rather than left to be rediscovered. This is
precisely the quantity **ADR-040** (hardware envelope for local generation, `Proposed`) was
raised to pin down, and these are the first numbers on record for it.

## 4. What is still owed

The Tier-2 benchmark statement a generation-content change owes is **not** in this record.
What is owed:

- The three-arm local comparison — today's prompt + retry fix, the pre-`ff7ec5b` prompt +
  retry fix, and today's prompt *without* the retry fix (which is simply `origin/main`) —
  scored with `bench/score_efficacy_render.py`. At the costs in §3 that is 6–12 hours of
  wall clock on this box, so it is a deliberate scheduling decision, not something to start
  by reflex.
- The shipping model (`groq`). Gated on spend authorization, unchanged.
- Host-side surfacing of `retry_source_dropped`; Python emits it, `PromptPanel` does not
  read it yet.

Until that comparison exists, **PF-081 stays open in `docs/BUGS.md`** and the first
"Assumed, never checked" claim in `STATUS.md` stays where it is. The fix landing is not the
evidence; the evidence is a rate.
