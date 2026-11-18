# Three-arm local measurement: PF-081, PF-079's rule, and a 0pp gap — 2026-11-18

Point-in-time record. Raw records and full method: `bench/results/pf081_rate/`
(see its `.PROVENANCE.md` for the two deliberate deviations from the product).

**This measurement does not move STATUS.md's first "Assumed, never checked" claim, and the
reason is itself the main finding.** Four results, in descending order of how much they
should change what anyone does.

## The slice

`dynamics` × tier `L3` × 3 reps × 3 arms, local `ollama` / `qwen2.5-coder:7b-16k`, $0.
The slice is on target by construction: `dynamics-02` is *"a brick-wall limiter for
mastering"* and `dynamics-04` is *"an upward expander to bring out quiet details"* — PF-079's
two root-caused shapes, verbatim.

| Cell | target | A: today's prompt + PF-081 | B: pre-`ff7ec5b` prompt + PF-081 | C: today's prompt, no PF-081 |
| --- | --- | --- | --- | --- |
| dynamics-01 | compressor | compiled, renders safe | compiled, renders safe | compiled, renders safe |
| dynamics-02 | **brick-wall limiter** | compiled, renders safe | compiled, renders safe | compiled, renders safe |
| dynamics-03 | noise gate | compiled, renders safe | compiled, renders safe | compiled, renders safe |
| dynamics-04 | **upward expander** | **compile FAILED, 3 attempts** | **compiled, renders safe** | **compile FAILED, 3 attempts** |
| dynamics-05 | sidechain compressor | compile FAILED, 3 attempts | compile FAILED, 3 attempts | compile FAILED, 3 attempts |

Identical in all three reps of every arm.

| Arm | compiled | render-safe | compile rate | render-safe rate (of all cells) | **gap** |
| --- | --- | --- | --- | --- | --- |
| A | 9/15 | 9/9 | 60.0% | 60.0% | **0 pp** |
| B | 12/15 | 12/12 | 80.0% | 80.0% | **0 pp** |
| C | 9/15 | 9/9 | 60.0% | 60.0% | **0 pp** |

## 1. The compile→render gap is 0 pp in this slice, so the claim stays

Every patch that compiled also rendered safely — no silence, no NaN, no DC, no runaway
gain — in all three arms. PF-079's measured 25–40 pp overstatement **did not reproduce
here.**

That is not a refutation and must not be written up as one. PF-079's evidence is 325
compiled cells across four committed archives on two models; this is 5 prompts at one tier
on a 7B local model, and §3 below shows it is effectively n=1. A null result at this size is
what the project's own `COMPARISON_TOLERANCE_PP = 25` in `tools/generation_lane.py` exists
to anticipate.

What it does settle is narrower and still useful: **this slice is not the instrument that
can close the claim.** The claim in `STATUS.md` stays exactly where it is, and the work it
needs is the thing it always needed — the shipping model on a real grid, which is gated on
spend, not a cheaper local substitute.

## 2. The PF-079 rule costs one compile on this model — the exact shape it targets

`dynamics-04`, the upward expander, **compiles and renders safely under the pre-fix prompt
and fails to compile under today's prompt**, three attempts, in every rep, in both arms
that carry today's prompt. Arm A and arm C agree, so this is the prompt, not the retry fix.

The rule it is colliding with is the one `ff7ec5b` added for exactly this patch shape:

```
- Expander/gate gain_db: clamp after computing (min(gain_db,60)) — linear2db
  floors near -758dB on silence, not -inf. select2(cond,False,True) is NOT
  True-first — prefer ba.if(cond,then,else) for threshold/clip logic.
```

That rule was proven on **groq / `openai/gpt-oss-120b`, 6/6 render-safe**
(`docs/records/pf079-prompt-fix-landed-2026-10-20.md`). Nothing here contradicts that
result. What it shows is that the rule's effect is **not model-independent**: the shipping
model obeys it and stays safe, while a 7B local model given the same instruction writes a
program the compiler rejects. Filed as **PF-088**, not fixed — changing the prompt again
needs a shipping-model benchmark, which is the spend gate.

Worth stating plainly, because it is the uncomfortable half: the local lane is advertised
as the cheap way to catch "did a prompt edit break something badly," and on this evidence
the last prompt edit *did* break something on the local model, and nobody noticed for 29
days because the lane was never run against it.

## 3. The reps are not independent, so n=3 was n=1

4 of 5 cells emitted **byte-identical code in all three reps**. The local path is
effectively deterministic; the third rep cost the same as the first and bought nothing.

This independently reproduces the S0 conclusion already sitting on the unpushed branch
task/sig-check-and-diversity ("best-of-N cannot be measured locally") — two sessions
reaching it separately is a reason to treat it as settled. **Consequence for every future
local run: reps do not estimate variance, and `tools/generation_lane.py`'s `--reps 3`
aggregation is summing one sample three times.** That tool's comparison is still useful as
a change detector; it is not a confidence interval.

## 4. PF-081's effect is unmeasurable in this slice — 0 rescues either way

Arms A and C are identical cell for cell. Six cells retried in each; **zero were rescued by
a retry in either.** The failing cells fail on arity errors that a 7B model does not repair
in two attempts whether or not it can see the program.

So: the live payload proof stands (that is in
`docs/records/pf081-landed-and-local-envelope-2026-11-18.md` — the program demonstrably
reaches the model), and the **rate** PF-081 needs is still unmeasured. A slice where the
retry loop rescues nothing in either arm cannot distinguish them. The honest design for that
question needs cells that *do* get rescued, which means either a stronger model or
deliberately near-miss prompts.

## What this changes

- `docs/BUGS.md`: **PF-088 filed** (§2). PF-079 and PF-081 both stay `open`.
- `STATUS.md`'s first Assumed claim: **unchanged**, with §1 as the reason.
- `tools/generation_lane.py`: its throughput figure was already corrected in `76a84e2`;
  §3 adds that its rep aggregation does not do what its name implies.
- Nothing about PF-079's published finding changes. Nothing was claimed that was not run.

## What `STATUS.md` owes, and why it is not written here

`STATUS.md` is single-writer, and the only rewritten copy of it lives on a **different**
unpushed branch (docs/question-spine-2026-11-18, which reconciled it on the same day).
Adding these entries there was tried and **correctly rejected by the project's own
controls**: `tests/test_control_wiring.py`'s ID-resolution and dead-path checks failed with
`STATUS.md -> PF-088`, because on that branch the PF-088 row and these records do not
exist. That is the check working exactly as designed — a live document citing an ID that
resolves to nothing — so the edit was reverted rather than the check worked around.

So, owed **after both branches land**, in whichever order:

1. Broken #2 (PF-081) gains: fix landed, proven live on the real provider, row stays open
   because the rate is unmeasured — 6 cells retried in both arms, 0 rescued in either.
2. A new ranked Broken item for **PF-088** (§2 above).
3. The first "Assumed, never checked" claim gains the 0 pp result from §1 **and the
   explicit statement that it does not close the claim** — same denominator caveat, same
   n=1 caveat.

Writing those three before the branches merge would mean a live document pointing at rows
that are not yet in the registry it is checked against. The information is not lost: it is
in this record, in `docs/BUGS.md`'s PF-088 row on this branch, and in the commit messages
of `a4678fd`, `76a84e2` and this commit.
