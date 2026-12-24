# What docs/BUGS.md said besides its bugs

Moved here unchanged on 2026-12-24, when the bugs became records in `registry/bugs/` (ADR-047).
History only: `registry/README.md` has the current rules.

---

# PluginForge — Bug Registry

**The durable, IDed source of truth for defects.**
Seeded 2026-07-23; reconciled against HEAD 2026-07-27. Read alongside `STATUS.md`,
`COLLABORATION.md`, `CLAUDE.md`. (The S5-lane ownership model and `docs/FLEET.md` are retired —
this file is now maintained by whoever is working.)

## Why this file exists
Before this, defects lived only as prose in `STATUS.md`'s "Broken — ranked" and "Assumed,
never checked" sections — which COLLABORATION.md §5 *rewrites* every session. Once a bug dropped
off the top-N list it survived only in git history: no stable ID, no cross-session record, no
way to say "PF-003 is the one we fixed in `d10f59e`." This registry is that record.

## How it relates to STATUS.md
- **BUGS.md is the durable, IDed source.** Every defect gets a permanent `PF-NNN` here and stays
  (as `fixed`/`wontfix`), it is never deleted.
- **STATUS.md "Broken — ranked" is the live top-N view** and should reference IDs (e.g.
  "Broken #1 → PF-002"). The two are synced by hand, and **they have drifted twice**: on
  2026-07-27 ten entries here said `open` while their fixes were live in the tree. When they
  disagree, believe neither — read the code at HEAD and fix both.
- IDs are assigned in discovery order and never reused.
- **A row flips to `fixed` only after someone reads the cited code at HEAD.** A commit message
  claiming a fix is not evidence; that assumption is what produced the drift above.

## Conventions
- **Severity:** `critical` (product doesn't work / data loss) · `high` · `medium` · `low`.
  Original arch-review P0/P1/P2 grades noted in the detail where they apply.
- **Status:** `open` · `in-progress` (fix in flight) · `fixed` (resolved by a code
  change) · `closed` (resolved by evidence — a benchmark result, a registry
  reconciliation, a withdrawn hypothesis — not a code change) · `wontfix`.
- **Lane:** owning FLEET.md lane responsible for the fix (S5 records; S5 never fixes).
- **File:line** is given at HEAD where meaningful; where a working-tree draft has moved lines,
  both are noted in the detail.
- **`Closed` is a closure-NOTE column, not a date column.** It carries a sha, a date, a
  phrase, or `—`. Two consequences worth knowing before you read it as a date: a bare date
  in this cell on an `open` row is a defect in the row, not a closure (PF-074 was the only
  such row; corrected 2026-11-02); and **`pending commit` is a placeholder**
  on 13 July-2026-era `fixed` rows — PF-012, PF-014, PF-025, PF-026, PF-028, PF-031, PF-034,
  PF-036, PF-037, PF-040, PF-044, PF-047, PF-048 — meaning the fix landed before this
  registry recorded shas. It does **not** mean a commit is still owed. Read `git log` for
  the sha rather than treating the phrase as live work; they were deliberately not chased
  individually on 2026-11-02 because each would need its own history read to avoid writing
  a new false claim, which is the exact failure that pass existed to fix.

---

## Routing & fix plan (2026-07-23) — HISTORICAL

> **Superseded 2026-07-27.** This section routes bugs to FLEET.md lanes (S1…S6) and a
> cross-lane request log. That apparatus was retired; `docs/FLEET.md` no longer exists. Every
> code defect it routes below is now **fixed** — see the registry. It is kept because the
> reasoning about *who owns what* still explains several design choices, but do not use it as a
> work queue. The live queue is the registry table plus STATUS.md.

**Purpose.** Get every open defect in front of the lane that owns the code, with a concrete fix
shape and a coordination path, so no bug sits unseen between sessions. S5 records and routes; S5
does **not** fix. Routing to another lane happens through the **FLEET.md Cross-lane request log**
(overseer routes and closes) — the rows below are what S5 proposes the overseer append. Awareness
also rides each lane's own change-report loop.

### Coordination hotspot — RESOLVED (was `PluginEditor.cpp:191`)
The Task-0 split (`471d045`) landed: req #4 (`loadFaustCode(prompt)`) is **done**, and the generate
thread + call site moved into `PromptPanel.cpp` (`:284`/`:300`). So the former req-#4 ⇄ PF-006
call-site collision no longer exists — the two are now separable. PF-006 remains open in its new
home; ownership is being settled between S3 (req #10) and S2 (req #16). See the PF-006 detail.

### Per-lane routing

**S1 Backend Core** — owns `PluginProcessor.*`, `FaustEngine.*`, `ParamPool.*`, `llm/*`, `tools/*`,
hooks-adjacent tooling.
- **PF-002** (state persistence) — **FIXED `c34bbb6`**, moved to Closed archive. Committed + tested
  (StatePersistenceTest 33/33, ASan/UBSan clean). The residual §2 trigger-3 format gate is
  **discharged**: confirmed by the human 2026-07-27, with `<SlotLabels>` dropped from v1 as
  part of that confirmation. See the Closed archive entry for the amendment.
- **PF-018** (live-DSP sample-rate re-init) — S1 fix. `prepare()` must re-init the live DSP (or
  mark it stale and trigger the async recompile path) when `sampleRate`/`blockSize` change while a
  DSP is live, not only store the members. Pre-existing, out of the P11 scope S1 flagged. Tier 2
  (audio-thread-adjacent): needs a primary source (`faust/dsp/dsp.h` `instanceInit`/`init`) cited
  by file:line and a test.
- **PF-015** (`check_rt_safety.py` can't follow a call graph; `pushToFaust` unscoped) — S1 fix.
  Extend the hook to also scope `ParamPool::pushToFaust` and refresh its stale docstring (`:9`
  still cites the PF-017 stray def as live). COLLABORATION.md §7 item 1.
- **PF-014** (no user-prompt telemetry in `generate.py`) — S1, low priority; opt-in/privacy is a
  design question, park behind PF-008-class work.

**S3 Plugin UX / S2 Prompting UX** — `PluginEditor` shell (S3) and `PromptPanel.*` (S2).
- **PF-006** (editor generate-thread shutdown UAF) — high severity, **still open**, now flagged
  in-code (`dc3d423` `TODO: VERIFY` marker at `PromptPanel.cpp:164`). Post-split the thread lives
  in S2's `PromptPanel.cpp`. **Owner: S2** (overseer ruling req #16, `d442dd2`), folded into the
  PromptPanel Tier-2 rework: owned+joined worker + `std::atomic<bool>` abort + `child.kill()`,
  mirroring PF-003/`d10f59e`. S5 closes on that commit.
- **PF-005** (8-of-64 knob cap) — **FIXED `2e129cd`** (S3 Wave-1 auto-layout), moved to Closed
  archive. Build green at HEAD; runtime/eye check still worth doing (advisory A1).

**S4 Testing** — owns `tests/*`, `host/tests/*`, the P6 battery, CI proposals.
- **PF-008** (nothing ever heard) — S4 authors the copy-pasteable listening script; execution
  needs the human's ears. Highest-value verification-debt item — unblocks trusting PF-001.
- **PF-009 / PF-010** (void baseline / prompt unmeasured) — S4 re-runs the benchmark against the
  unified prompt; overwriting `.prompt_baseline.json` is a §2 trigger-1 act needing human
  authorization (FLEET gate). Coupled: one authorized run closes both.
- **PF-011** (efficacy pilot) / **PF-013** (semantic fidelity, `--judge` off) — S4, after the
  baseline is re-established. **PF-016** (CI never green with prompt steps) — S4 proposes; the five
  Ubuntu-Faust `TODO: VERIFY` items are build/dependency-gated (overseer/human).
- **PF-012** (no cross-model comparison, ADR-008) — S4, lowest priority; a study, not a fix.

**Overseer (S6)** — routing + STATUS/gate authority.
- Append the cross-lane request rows below; flip the PF-002 gate once sign-off is confirmed; fold
  the IDs into STATUS.md per the earlier sync proposal.

### Cross-lane request rows S5 posted (status as of 2026-07-23)
| # | Bug | To | Status |
|---|---|---|---|
| #10 | **PF-006** shutdown UAF | **S2** (ruling `d442dd2`, req #16) | open — owner resolved to S2; folded into PromptPanel Tier-2 rework. Relocated to `PromptPanel.cpp:284,300`, flagged (`dc3d423`). |
| #11 | **PF-018** live-DSP SR re-init | S1 | open — S1 acked; fix when in scope. (Req #5 can be closed by overseer.) |
| #12 | **PF-002** reconcile | Overseer | **resolved** — landed `c34bbb6`; PF-002 → fixed. Only the §2 format sign-off (human) remains, tracked in STATUS "Waiting on you". |

---

## Detail

Entries stay here in discovery order once written, and carry their own status line. A bug that
closes gets its status flipped and a **CLOSED** paragraph appended saying what was verified at
HEAD — the investigation prose is the most valuable thing in this file, and moving it to an
archive on close has twice meant it was quietly dropped instead.

**Reconciled 2026-07-27.** Ten entries below were marked `open` while their fixes were live in
the tree — PF-006, PF-008, PF-015, PF-016, PF-018, PF-019, PF-020, PF-021, PF-022, PF-023. Each
was re-verified by reading the cited code at HEAD, not by trusting a commit message. This is the
same declared-vs-actual drift CLAUDE.md records three prior instances of, inverted: the registry
declared broken what was already fixed. Cheaper than the other direction, but it still misroutes
work, and it is why the day that found it started here.
