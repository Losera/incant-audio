---
name: Deck task
about: A unit of work an agent may be dispatched onto. Every field must be filled before `deck task ready` will mark it agent:ready.
title: ''
labels: ''
assignees: ''
---

## Contract

- Objective:
- Scope (paths):
- Acceptance (command):
- Stop condition:
- Change kind: routine
- Owner: Unassigned
- Evidence tier: 1 or 2, decide per COLLABORATION.md section 3

`deck task ready <n>` refuses this issue until every field above carries a real
value. An empty field, a field still holding this template's prompt text, and a
field starting with TBD / Unassigned / Pending all count as unfilled.

**Objective** — what this task is for, in one or two sentences. Not the solution.

**Scope (paths)** — the only paths the agent may touch. The dispatch prompt tells
it to work "only on the paths its Scope names", so an unlisted path is out of
bounds. Name directories where that is the honest answer.

**Acceptance (command)** — the command that proves the task is done, runnable as
written. `tools/check.sh fast` is the usual floor; name the specific test or
harness when there is one. "It works" is not a command.

**Stop condition** — when to stop and hand back rather than keep going. A round
count, a failing check that is not this task's job to fix, or a decision that
needs the owner.

**Change kind** — one of: `routine`, `architecture`, `contract`, `schema`,
`environment`, `concurrency`, `flow`, `refactor`. This is the only field whose
*value* is validated, so a typo is refused rather than ignored. Anything other
than `routine` waits for the owner's semantic review before merge
(merging belongs to the owner, COLLABORATION.md section 7).

**Owner** — the human accountable for the semantic review and the merge. Only
the owner runs `deck land`; Claude is blocked from it by
`.claude/hooks/check_bash_denylist.py`. Replace `Unassigned` with that person's
GitHub handle; deck refuses the placeholder.

**Evidence tier** — PluginForge's own bar, from COLLABORATION.md section 3, and
the reason this template is not deck's stock six fields.

- `1` **routine** — Python, docs, bench harnesses, tests, CMake, non-realtime
  C++, tooling. To land: the suite passes and the change is reported.
- `2` **consequential** — anything on or synchronizing with the audio thread,
  `std::atomic` or explicit memory ordering, the APVTS to Faust parameter
  mapping, a wire contract, or the generation prompts. All three are required:
  a primary source cited by `file:line` (library behavior is read, never
  recalled), a test or runnable check added or extended, and an explicit
  statement of what was **not** verified.

Tier 2 is a property of what the change touches, not of how large it is. A
one-line change to `pushToFaust` is Tier 2; a thousand-line docs pass is Tier 1.
