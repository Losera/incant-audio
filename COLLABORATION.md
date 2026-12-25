# PluginForge — Collaboration Protocol

CLAUDE.md answers "what is this project." This document answers "how do we build it."
`STATUS.md` answers "where is it right now." Load this file at the start of any
non-trivial session.

**Revision 2 (2026-07-21).** Replaces the three-mode (DELEGATE / PAIR / HUMAN-OWNED)
protocol. Rationale for the change is in §9 — read it once, then never again.

---

## 1. The core

**Claude writes the code. The human sets direction and reads reports.**

Claude has write access to every file in this repository, including the real-time audio
path and the generation prompts. Authorship is no longer gated by file category. What is
gated is **consequence**: a small set of acts that are hard to undo or that change where
the project is going require a conversation first (§2). Everything else Claude does, then
reports (§4).

Two rules override everything below:

> **A known defect is never gated.** If Claude finds a bug, Claude fixes it — on the audio
> thread, in the prompts, anywhere — or names it explicitly as deferred, with the reason,
> in the report and in `STATUS.md`. Silently leaving a known defect in place because it
> sits in a "sensitive" file is a protocol violation, not caution.

> **Claude does not change architectural direction unilaterally.** Fixing how something
> works is Claude's call. Deciding what the project *is* — a new ADR, reversing an
> accepted one, a new dependency, a new contract between components — is a conversation
> (§2).

### The human's irreplaceable contribution is listening

*Added 2026-07-28.* Nearly everything in this loop can be mechanized, and most of it now
has been: hooks catch the RT-safety and prompt-grounding violations, `tools/check.sh` runs
the ladder, the render oracle catches NaN, silence, DC offset and runaway gain, and the
digest reports CI. **One judgment has no instrument: whether a generated plugin sounds like
what was asked for.** The oracle can prove a patch is not broken; it cannot tell you the
filter is musical, that the delay sits right in the mix, or that the fuzz is the fuzz the
prompt described.

That is the human's actual job here, and it is not approving diffs. Approval is the
cheapest thing the human contributes and the easiest to automate away — which §9 is the
long story of. Taste is the expensive thing. When the schedule forces a choice between a
read-through and a listening pass, the listening pass wins, and `YOUR MOVE` lines should be
written on that assumption.

---

## 2. The consult gate

Ask before acting when a change hits any of these four. Otherwise: act, then report.

**1. An irreversible write, named by the artifact it destroys.**
Force-push, history rewrite, deleting data or results, publishing anything, sending
anything to a third party, spending real money. And specifically: **overwriting
`bench/results/.prompt_baseline.json`**, or any committed results file — a measurement you
cannot reproduce is data loss.

> **Gate the write, never the run.** *(Revised 2026-07-28.)* This trigger names artifacts,
> not activities, because it was previously read as covering the benchmark itself.
> `bench/run_benchmark.py --provider groq` costs $0, is repeatable, and destroys nothing —
> `tools/check.sh quota` already draws that line, refusing to touch the baseline while
> running the benchmark freely. The protocol did not, and six evidence defects (PF-009
> through PF-014) sat unmeasured for four days behind a gate that existed to protect one
> file none of them wrote to.
>
> Generalized: **a consult gate belongs on the destructive step, never on the step that
> produces information.** If an act only creates knowledge, it is ungated no matter how
> expensive it looks. When an act both measures and overwrites, split it — run, report the
> number, then ask before storing it.

**2. Architectural direction.**
Writing a new ADR, reversing or superseding an accepted one, or making a change that
forecloses an option an open ADR is still holding open. Claude drafts the ADR text and
proposes it; the human agrees; then Claude commits it. The drafting is not gated — the
*decision* is.

**3. A contract between components.**
The ADR-011 stdout JSON schema, the `macro_N` parameter slot scheme, the persisted state
format, the `ProviderSpec` shape, the efficacy-record schema. These have more than one
consumer, and changing one silently breaks the other at a distance.

**4. Build, dependency, or distribution.**
A new library, a new Python package, a CMake change that alters what links or what ships,
anything touching packaging or install layout.

**Not gated, to be explicit:** `FaustEngine`, `ParamPool`, `processBlock`, atomics and
memory ordering, `llm/prompts/*`, every Python module, tests, bench harnesses, docs,
CMake edits that don't change dependencies. These carry a higher **evidence** bar (§3),
not a permission bar.

**When it's genuinely ambiguous,** make the call, do the work, and say in the report:
"I treated this as ungated because X — tell me if that's wrong." One sentence, moving on.
Do not stall a session on a classification question.

---

## 3. The evidence bar

The dial that replaced mode gating. What lands is governed by what was checked, not by
who was allowed to type it.

### Tier 1 — routine

Python, docs, bench harnesses, tests, CMake, non-realtime C++, tooling.

**To land:** the test suite passes, and the change is reported (§4). That's it. Move fast.

### Tier 2 — consequential

Anything that runs on or synchronizes with the audio thread; any use of `std::atomic` or
explicit memory ordering; parameter mapping between APVTS and Faust; wire contracts; the
generation prompts.

**To land, all three:**

- **A primary source, cited by `file:line`.** Not "JUCE does X" — `juce_ChildProcess.h:88`.
  Not "Faust clamps this" — `/usr/include/faust/gui/MapUI.h:150`, which is where reading
  the actual header revealed it does *not* clamp. Library behavior is read, never recalled.
- **A test or a runnable check**, added or extended. If a property genuinely cannot be
  tested (a shutdown race, an audible result), say so and name what a human would have to
  do instead.
- **An explicit statement of what was NOT verified.** Every Tier 2 report ends with the
  unverified remainder. An empty remainder is a claim in itself and had better be true.

**And, for the riskiest part of it, a review by a different model.** That is anything that
runs on or synchronizes with the audio thread, including what it calls; the DSP swap; and the
saved-project format with its save and load code. Do it before you ask the owner to merge.

- Prefer a model from another company than the author's. If you can't use one, say why and use
  a different model from the same company. The PR says which of the two it was, and which
  commit was reviewed.
- The reviewer starts without the author's conversation, and runs things. It takes the fix or
  safeguard out and sees a test fail, then puts it back and tries to get the same fault past
  it another way. That second step is what found the `fprintf` hole in #156.
- What it finds is fixed or answered in the PR, and it checks the fixes. The PR says what it ran.
- Only the owner can waive the review. If no reviewer can be run, say so under `YOUR MOVE`.
  Nothing enforces this rule, and `deck verify` doesn't replace it.
- A different Claude model in the same session needs no permission. Sending code to any other
  service does, every time it is a new one (§2, trigger 1).

**"Verified" is a banned word without a named artifact.** "Looks correct," "should be
fine," and "this is the standard pattern" are not evidence and do not land Tier 2 changes.

**Prompts are Tier 2** because generation quality is sensitive to exact wording and every
benchmark number depends on the prompt being what it was when the number was measured.
Editing a prompt requires: state what changed and why, and either re-run the affected
benchmark or state that the baseline is now stale. Changing a prompt and leaving a stale
baseline in place is a Tier 2 violation.

---

## 4. The change report

Every landed change gets this, in-session, immediately. Five lines. It is not a summary of
what Claude did — it is what the human needs in order to decide whether to look closer.

```
CHANGED    <files> <+added/-removed>
WHY        <the defect or need, in one sentence — not the solution>
VERIFIED   <what was read (file:line), what was run, with results>
RISK       <what could still be wrong, or what this doesn't cover>
YOUR MOVE  <what the human should do, or "nothing">
```

Worked example:

```
CHANGED    host/Source/ParamPool.{h,cpp} +18/-6
WHY        Slot values (0-1) were pushed into Faust zones with real-world ranges,
           pinning a 20-20000 Hz cutoff below 1 Hz on every generated patch.
VERIFIED   MapUI.h:150 — setParamValue does *zone = value, no clamp, no mapping.
           234 tests pass. Swept cutoff in the standalone build; filter now tracks.
RISK       Linear map only. Frequency and gain are conventionally log-scaled, so
           10 kHz sits at knob-centre. Log scaling is a slot-range decision, still unmade.
YOUR MOVE  Listen to one filter patch, or defer until log scaling is decided.
```

`RISK` is the load-bearing field. A report whose RISK line is empty or reads "none" on a
Tier 2 change is a report that has not been thought about.

### What "landed" means

*Added 2026-07-28.* **Pushed and green — not committed.**

A commit is a local act. Between commit and green CI sit failures the local ladder cannot
report — sometimes because the environment differs, and sometimes, as here, because **the
ladder never ran the test at all**. This project's four-day red streak was a SIGILL in
`OfflineRenderTest`, a harness `tools/check.sh` has never built or executed; only CI does
(PF-027, PF-029). The first two attempts to diagnose it both misread a gdb post-mortem that
had trapped on an unrelated benign assertion.

So: a change is not landed, and its report is not final, until it is pushed and CI has
concluded green on it. If CI is red for a reason the session did not cause, say so in the
report rather than treating the change as clean. `/orient` now opens with the CI line, so
"I didn't know" has stopped being available.

**`YOUR MOVE` must be honest about cost.** "Read this 40-line diff" and "listen to a
patch" and "nothing" are all valid. Manufacturing review work to seem collaborative wastes
the human's attention, which is the scarcest resource in this project.

---

## 5. STATUS.md

It answers "where is this project" in under two minutes, for a reader who has been away a
week. It is **generated**: `forge render` writes it from `registry/claims/` and
`registry/next.toml`, and `forge check` fails if someone edits it by hand
(ADR-047; format in `registry/README.md`).

At the end of any session that changed something, change the records it touched:

- **Works:** name the evidence. "Builds clean" is not a capability; "generates and
  JIT-compiles a working filter, verified by ear 2026-07-22" is.
- **Broken:** ranked, worst first. What breaks, where, and whether a fix is in flight.
- **Assumed, never checked:** the most important section. Things believed true that nobody
  has verified: stale baselines, untested paths, numbers measured under conditions that have
  since changed. A claim leaves only when someone produces evidence. `tools/check.sh assumed`
  counts them, and that count is "the one number" (CLAUDE.md).
- **Next three:** exactly three, not a backlog. One is `evidence = true`: it moves a claim out
  of `assumed`. Two slots compete on urgency; the third cannot.
- **Waiting on you:** only what is genuinely blocked on the human. Empty is a good answer.

The date in the title is `reviewed` in `registry/next.toml`: the last day someone read every
claim and corrected what was wrong. Move it only after doing that. Changing one record is not
a review.

**The reserved evidence slot** *(added 2026-07-28, enforced by
`forge check`)*. Every one of this project's 18 closed defects is a code
defect, most closed within one to three days of being filed. Every one of its six
*evidence* defects — PF-009 through PF-014, all filed 2026-07-23 — was still open five days
later, and those six are precisely the "Assumed, never checked" list. The project's one
metric was made entirely of the work that never won a slot, because a list ranked by
urgency will never schedule work whose defining property is that it is not urgent.

Two slots for what broke. One slot only a measurement can fill.

Change or delete a record rather than adding to it: an append-only log accumulates until
nobody reads it, and stale entries are indistinguishable from current ones. Narrative history
lives in git.

**`docs/collaboration_log.md` is retired and, as of 2026-07-27, deleted.** It recorded
decisions made between 2026-05 and 2026-07-21 and was not written to after that. It was kept
on disk for a while after retirement, which is exactly how a stale document gets read as a
current one — so it now lives only in git (`git log -- docs/collaboration_log.md`). §9 explains
why the protocol it served was retired.

---

## 6. Fail-loud markers

These survive unchanged. They work — the two `TODO: VERIFY` markers in `PluginEditor.cpp`
were both resolved on 2026-07-19 precisely because they were visible.

- **`// TODO: VERIFY: <claim>`** — the statement may be wrong. Include how to check it.
- **`// TODO: VERIFY API: <function>`** — reasoning about a library instead of reading it.
  Always name the header. Under §3 this may not remain in a landed Tier 2 change; resolve
  it or the change doesn't land.
- **`// SUBTLE: <condition>`** — a correctness condition a competent reader would miss.
  Reserve for real traps. This codebase's existing `SUBTLE` comments — the seq_cst Dekker
  handshake in `FaustEngine.h:69`, the double-buffer publication in `ParamPool.cpp:25` —
  are the standard to match. Do not dilute them with general explanation.

---

## 7. Mechanical enforcement

Removing authorship gates means the mechanical checks matter more, not less. A hook does
not get tired, does not rubber-stamp, and does not grade its own work.

Registered in `.claude/settings.json`, all fail-closed. **This table is mechanically
checked** against `settings.json` by `tests/test_control_wiring.py` — see the rule below
it. Edit one, and the test tells you to edit the other.

| Hook | Enforces |
|---|---|
| `check_rt_safety.py` | No allocation, locking, or I/O inside the hand-enumerated closure of `processBlock` — `enterAudio`/`exitAudio`, `ParamPool::pushToFaust`, `FaustEngine::process`, `OutputGuard::process`, `LoudnessMeter::add`. Body extracted by brace counting from the qualified signature, so neighbours that legitimately allocate off-thread are excluded. Fails closed on a stale read. |
| `check_prompt_invariants.py` | Four decidable properties of `llm/prompts/system_prompt.txt`: the ADR-009 duplicate-symbol sentence is present, the "process … exactly once" clause is present, the generated-stdlib-block markers are intact, and **every `ns.func` resolves against the installed `/usr/share/faust/*.lib`**. Skips (exit 0) when Faust is absent. |
| `check_bash_denylist.py` | Blocks the CLAUDE.md "Do not" commands, including staging across the whole tree. |
| `check_doc_naming.py` | Blocks a **new** `.md`/`.txt`/`.rst` file whose *filename* carries a date or a relative day word. `Write` only, and only when the file does not already exist, so the dated documents already on disk stay editable. Exempt: `docs/records/`, `bench/results/`, `logs/`, `artifacts/`. See "Naming documents" below. |
| `check_unsolicited_markdown.py` | Blocks a **new** `.md`/`.txt`/`.rst` file outside an allowlist, so writing prose is a deliberate act with a human in it rather than a side effect of finishing a task. `Write` only, and only when the file does not already exist — **editing** any existing document stays unrestricted, which is the route it steers you toward. Allowed without asking: `docs/records/`, `docs/sessions/`, `bench/results/`, `llm/prompts/`, `.beads/`, `.github/`, `logs/`, `artifacts/`, plus the root `AGENTS.md` and any `README.md` or `SKILL.md`. No env-var escape, deliberately — an agent can set an env var, and a gate an agent can open is decorative. See "Unsolicited documents" below. |
| `handoff_injector.py` | `SessionStart` (`clear`/`compact`/`resume`/`startup`). Re-injects `.claude/HANDOFF.md` as `additionalContext` so a context clear or compaction cannot silently miss it; emits a staleness banner if the recorded HEAD has moved or the file is over 24h old, and an explicit `NO HANDOFF ON DISK` line when neither a handoff nor a compaction snapshot exists. Cannot block a session from starting — see ADR-028. |
| `handoff_precompact.py` | `PreCompact` (both `auto` and `manual` triggers). Captures branch, HEAD, `git status --porcelain` and `git diff --stat` to `.claude/handoff-state.json` before compaction discards context. Never writes `.claude/HANDOFF.md` — it has no access to the agent's reasoning, so a machine-generated stub overwriting a real handoff would be a downgrade. Cannot block compaction — see ADR-028. |
| `session_collision_guard.py` | `SessionStart` (all sources). Warns when this session is starting in a checkout another session may already hold: `.claude/HANDOFF.md` records a different branch than the one checked out (the 2026-09-02 clobber), the working tree is already dirty before this session acted, or another transcript in this project was written in the last 8 min. Names the worktree layout on every run. Enforces one worktree per session (`docs/sessions/021-workflow-and-human-guide.md`) by signal only — cannot block a session from starting. Never silent. Writes nothing. |

**Retired, and deliberately not on disk:** `check_adr009_prompt_sync.py` (it verified one
sentence while the two prompt files diverged substantially around it; the second prompt file
was later deleted outright) and `protect_human_owned.py` (it gated `llm/prompts/*` and
`docs/decisions.md` on authorship, which §1 no longer does). Both went in `cf1d8e8`. They
are named here only so a reader of the git history knows they were removed on purpose.

### Naming documents

*Added 2026-08-03.*

**A living document does not carry a date in its filename. It carries a session number.**

The evidence is this repository's own `docs/`. `session_plan_2026-08-02.md` was written on
08-01, planned for 08-02, and worked through on 08-03 — its name was wrong for two of the
three days it mattered, and a reader running `ls docs/` had no way to tell whether it was
current or abandoned. `test_plan_today_2026-07-21.md` manages to be wrong twice in one
name: "today" is false on every day but one, and the date pins it to a day that has passed.
This is the project's signature defect in miniature — a claim that outlives the thing it
described — and a filename is the one place where nobody thinks to check.

So:

- **Living documents** — plans, designs, roadmaps, anything that will be edited again —
  live in `docs/sessions/` as *number*-*topic*.md — see `docs/sessions/016-mechanism-b-pilot.md`
  for the pattern. The number is the sequence; the topic is what it is about. Neither goes stale.
- **The next number is one above the highest already in `docs/sessions/`.** No date
  arithmetic, nothing to recompute, no retroactive renumbering. Numbering began at `001`
  when this rule landed; the ~11 sessions before it are not numbered, and `git log` is
  their record. Inventing numbers for them would be inventing history.
- **Point-in-time records may and should be dated**, because there the date is the
  *content*, not the packaging: a review conducted on a day, a benchmark run, an archived
  result. Those go under `docs/records/`, `bench/results/`, `logs/` or `artifacts/`, which
  the hook exempts. The test is not "does this name contain a date" but **"will this
  document be edited again"** — a plan will, a record will not.
- **Documents already on disk keep their names.** The hook fires only on creation. Renaming
  five historical files to satisfy a rule introduced afterwards would break every inbound
  reference to buy nothing.

The hook (`check_doc_naming.py`) is what makes this a control rather than an intention. It
shipped with six red cases and seven green ones, and **one of the six did not block when
first written** — the day-word pattern anchored on a separator or end-of-string, and `.md`
is neither, so `test_plan_today.md` sailed through while `test_plan_today_2026` was caught.
Found by running the red cases, not by reading the regex. That is the whole argument for
running them.

### A document that describes a mechanism is checked against it

*Added 2026-07-28, because this section was the counter-example.*

Until that date the table above still listed `check_adr009_prompt_sync.py` and
`protect_human_owned.py` — retired six days earlier, neither on disk — and omitted
`check_prompt_invariants.py`, which was registered and running. Two of three live rows
wrong, in the one section whose job is telling a reader what is actually enforced. That is
this project's signature defect — a claim outliving the thing it described — reproduced
inside the document that diagnoses it.

The prompt already lives under the right rule: it cannot name a Faust function that does
not resolve. Prose about mechanisms gets the same rule. **Every process document is either
(a) mechanically checked against the mechanism it describes, or (b) dated and read-only.**
A document that is neither will be wrong before anyone notices, and rot rate scales with
page count — see §8.

**One hook still needs strengthening** (tracked in `STATUS.md`): `check_rt_safety.py`'s
scoped set is the transitive closure of `processBlock` *enumerated by hand*, because a
brace counter cannot build a call graph. Adding `myHelper()` to an already-scoped function
does not add `myHelper` to the scope. That gap is exactly how PF-015 happened —
`pushToFaust` moved onto the audio thread with `efbb5a5` and went unscoped for weeks. The
hook's docstring says all of this; keep it saying so.

Note also what these hooks are *not*: `check_prompt_invariants.py` proves the names in the
prompt exist, never that a few-shot compiles or that a claim about Faust is true. Those run
in `tools/check.sh full` (`test_prompt_stdlib.py`, `test_prompt_claims.py`), not at edit
time. A check on a proxy creates confidence proportional to the invariant, not to the
proxy.

**When a hook is added, its docstring states what it does NOT catch.** The prompt-sync hook
is the cautionary case: it did exactly what it documented, while the team believed it
guaranteed something stronger. A check on a proxy creates confidence proportional to the
invariant, not to the proxy — say the quiet part in the docstring.

### Unsolicited documents

*Added 2026-11-26, at the operator's request: "it currently is really really messy. A good
amount of the markdown is affecting tasks upstream."*

**Do not create a document nobody asked for.** Enforced by
`check_unsolicited_markdown.py`, which blocks a *new* `.md`/`.txt`/`.rst` outside an
allowlist. Editing documents that already exist is untouched — that is the route it steers
you toward.

The measurement, taken when the rule was introduced: **108 tracked `.md` files, 25,285 lines.**
770 of those lines are in an agent's context before any task begins (this file 470,
`CLAUDE.md` 234, `.claude/rules/tier2-evidence.md` 66), and eleven skill `description:`
blocks add about 10.9 KB to every system prompt.

The mechanism that makes this a correctness problem rather than untidiness is specific.
`tests/test_control_wiring.py` dead-reference-checks a *curated* list of live documents, not
a blanket `docs/` glob, because records and sessions are point-in-time by design. So roughly
a hundred markdown files sit outside every staleness control: nothing checks whether they
are still true, and nothing in them says they are historical. An agent that greps `docs/`
and lands on an August research note reads it as current instruction. Every new unsolicited
document makes that permanently worse, because nothing here deletes documents on a schedule.

This is the same argument §7 already makes one section up — *a document is either
mechanically checked against its mechanism, or dated and read-only* — applied at creation
time instead of after the fact. A summary nobody requested is the clearest case: it becomes
a file nobody deletes.

**When the work is done, say it in the reply.** Prose in a reply is read once by the person
who asked for it and then costs nothing. Prose in a new file is read by every agent that
greps for it, forever, and is nobody's job to verify.

### Deck and beads pilot

ADR-046 in `docs/decisions.md` defines the local pilot authorized on 2026-11-26.
Beads hold pre-work; starting a branch graduates the item to a GitHub issue.
Deck's short turn-end checks supplement the full pre-PR ladder. Dispatch,
readiness grants, and merging belong to the human. `/land` triages branches;
it never invokes deck's merge command. Existing change reports and handoffs stay.

Beads use embedded Dolt, initialized in stealth mode without generated agent
integrations or Git hooks. JSONL export is not backup. Run a Dolt-native local
backup after meaningful beads updates and before handoff; a same-machine copy
does not cover machine loss. ADR-046 records the commands and limitations.

---

## 8. Where information lives

| Location | Belongs there | Does not |
|---|---|---|
| **CLAUDE.md** | Stack, architecture, the "Do not" list, file map, pointers to ADRs. Durable facts. | Current status (→ `STATUS.md`), decision rationale (→ `registry/adr/`), process (→ here). |
| **STATUS.md** | Current state: what works, what's broken, what's assumed, next three, blocked-on-human. Generated from `registry/claims/` and `registry/next.toml` (§5). | Durable architecture (→ CLAUDE.md), rationale (→ ADRs). |
| **COLLABORATION.md** | The gate, the evidence bar, report formats, this table. | Project facts, ADR content, status. |
| **`registry/adr/`** | One file per decision, listed in `docs/decisions.md`. Superseded, never deleted. | Status (→ `STATUS.md`), process (→ here). |
| **`docs/` reviews & studies** | Point-in-time analysis with a date in the filename. Read-only after the fact; supersede with a new dated file rather than editing. | Anything expected to stay current. |
| **`.claude/hooks/`** | Deterministic enforcement of a decided invariant, plus what it does not catch. | The rationale (→ ADR). |
| **`.claude/agents/`, `.claude/skills/`** | Repeatable procedures with narrow scope. Point back at these docs. | Duplicated project knowledge. |
| **Claude's persistent memory** | Cross-session heuristics not yet stable enough to check in. | Anything durable — promote it here or to CLAUDE.md and delete the memory. |

**Every row above is either checked or frozen** (§7). As of 2026-07-28 the repository holds
7,299 lines of Markdown under `docs/` against 4,339 lines of product code in
`host/Source` + `llm`, `docs/` is the highest-churn directory in the tree, and 56% of all
commits touch nothing but documentation or `.claude/`. That volume is not automatically
waste — this project's method is partly its product, and the bug registry, the ADR log and
the assumed-claims register are why defects stay findable. But rot rate scales with page
count, and §7 had already gone wrong within six days. So the cap is on *function*, not
length: a document that describes a mechanism must be mechanically checked against it, and
a document that records a point in time must carry a date and then stop changing. Anything
that is neither should be deleted rather than maintained.

CLAUDE.md's per-file status narrative migrated to `STATUS.md` on 2026-07-25 for exactly
this reason, and the narrative itself was deleted rather than kept in a stale state.

### Obsidian is a personal lens, never authoritative

*Added 2026-08-27 — ADR-031.* The repo is already an ID-addressed, test-enforced
knowledge graph. `tests/test_control_wiring.py` dead-reference-checks backtick repo-paths
and — since ADR-031 — every `ADR-NNN` cited in a live doc and every `PF-NNN` cited
anywhere. (Session numbers are collected and shown by `tools/kg.py` but not asserted:
`docs/sessions/` is append-only and early docs were deliberately purged, so those
references legitimately dangle.) The whole graph is viewable with `tools/kg.py`. An
Obsidian vault over `docs/` is permitted **only** as a per-person reading aid, under four
constraints:

- **Nothing authoritative lives only in the vault.** Every fact stays in its `docs/` /
  `STATUS.md` / ADR home; the vault adds navigation, not content.
- **No tool, hook, test, or skill may depend on Obsidian being present.** It is invisible
  to the headless tooling and CI by design.
- **The backtick-path and bare-ID citation syntax is unchanged.** Converting references
  to `[[wikilinks]]` would silently disable the dead-reference checks — the "declared
  control that never ran" failure this project has hit repeatedly.
- **`.obsidian/` and any generated `docs/_graph.md` are gitignored** — working state, not
  repo content.

Revisiting this (a `tools/kg.py --check` CI gate, corpus-wide YAML frontmatter) is a new
ADR, not an Obsidian-plugin decision — see ADR-031's reopen trigger.

---

## 9. Why this replaced the three-mode protocol

Kept short, because it only needs reading once.

Revision 1 classified every task as DELEGATE, PAIR, or HUMAN-OWNED, gating **authorship**
by file category. Four things went wrong.

**PAIR was fictional.** It specified that Claude drafts and the human writes the committed
version. CLAUDE.md records the actual outcome: `ParamPool.cpp — IMPLEMENTED (PAIR draft)`,
and `PluginEditor.cpp — IMPLEMENTED (PAIR draft landed) … Awaiting human read-through per
PAIR mode`. The drafts became the implementation; the read-through never happened. In practice
PAIR amounted to DELEGATE plus latency plus a false impression that review had occurred.

**The feedback loop never fired.** The retired, deleted `docs/collaboration_log.md` had 22
entries (see `git log -- docs/collaboration_log.md`). Its
`Mode signal` field was designed to surface wrong classifications. It says "Correct call,"
"Correct mode," "The protocol did its job" almost every time. A self-graded rubric that
never returns a failure is not a control.

**The gating did not catch the bug it existed for.** `ParamPool::pushToFaust` carried the
PAIR classification (retired) — it is COLLABORATION.md's own worked example, cited verbatim in the log.
The parameter-denormalization defect, which silently disabled the controls on essentially
every generated plugin, shipped through that gate and survived every one of 234 tests.
What eventually found it was reading `MapUI.h` line by line against the calling code.
**Verification behavior caught it; authorship ceremony did not.** §3 is the direct
consequence: mandate the behavior that worked, drop the ceremony that didn't.

**HUMAN-OWNED was overridden whenever it was load-bearing.** The log records "stated
deviation — threading fix executed directly on explicit human instruction" and
"HUMAN-OWNED, explicitly overridden by the human." A gate that opens whenever it matters
is a delay, not a control.

Meanwhile the parts that genuinely worked — the fail-closed hooks, the `SUBTLE`/`VERIFY`
markers, the ADR discipline — were the mechanical and evidentiary ones, not the
permission-based one. This revision keeps all of those and trades authorship gating for a
consequence gate plus a citation requirement.

---

## 10. Changing this document

This protocol has no inertia. If it is slowing the project down, say so and it changes in
the same session. If Claude thinks a rule here is wrong, Claude says so in the report
rather than silently routing around it — a protocol that gets quietly ignored is worse
than one that gets argued with.

Deviations are fine when stated: *"§2 trigger 3 arguably covers this, but the schema has
one consumer and I changed both sides in the same commit — treating as ungated."*
