---
name: orient
description: Session-start orientation for PluginForge — injects live repo state plus the open half of STATUS.md (Broken, Assumed, Next three, Waiting on you) instead of reading the whole file. Run this at the start of any non-trivial session, before planning work, or when returning after time away. Trigger on "where are we", "what's the status", "what needs my attention", "catch me up", "/orient".
allowed-tools: Bash(${CLAUDE_SKILL_DIR}/../../../tools/status_digest.sh), Bash(${CLAUDE_SKILL_DIR}/../../../tools/catch_up.py --mark)
---

# Orient

Authorized 2026-07-27 to **replace** CLAUDE.md's former "read STATUS.md first, every
session" instruction. The digest below is the session-start read. Reading STATUS.md in
full is now the exception, not the default — see "When to read more".

Everything under the rule is computed at load time, not recalled.

---

!`${CLAUDE_SKILL_DIR}/../../../tools/status_digest.sh`

---

## How to use what is above

**The digest reports; it does not verify.** Every line under *Broken* and *Assumed* is
what the last writer of the record asserted. COLLABORATION.md §3 still applies: before
repeating any of it as fact in your own output, check it against the code, or mark it
*(unverified)*. This project's recurring defect is a claim that outlived the thing it
described — three hooks that never ran, a benchmark measuring a deleted prompt, a
"Current status" section that had been removed.

**`Assumed, never checked` is the metric.** Per CLAUDE.md, every piece of work should
move at least one claim out of that list. It cannot be improved by writing
documentation, which is the entire reason it is the number.

**A staleness banner is a warning, not a blocker.** If it says commits have landed since
the claims were last reviewed, the gap is the risk: work landed that nobody wrote down. Ask
what happened in those commits before trusting the Broken list to be complete.

## Catching the human up

**Only when the human typed `/orient` or asked to be caught up.** If you ran this yourself at
the start of a session, skip this section and don't mention it. Never start it in the middle
of work, before a merge, or while you were asked to work on your own.

The *Catch-up* section lists what merged since last time, by part of the app. If it says 0,
say so in one line and go on. Otherwise, before the open items:

1. **Tell them what is different now,** part by part, in plain words: what the part does, and
   what behaves differently. Read the pull requests and the code first; a title is not
   enough. Lead with what they would notice. Keep it to one screen, and leave out *Checks*
   unless something there needs them.
2. **Give them one thing to try** on their own machine, with the exact commands.
3. **Offer once:** "Want to test yourself on this?" If they don't take it up, drop it.
4. Run `${CLAUDE_SKILL_DIR}/../../../tools/catch_up.py --mark`.

If they do want to test themselves, do one of these at a time, and wait for each answer:

- **Predict, then see.** Ask one question about behaviour, "what will happen if ...?",
  without hinting. Then show the real result, and explain any gap.
- **Explain it.** They describe a part in their own words. Check that against the code.
- **Break it.** Agree on one small break and guess which test catches it. Make it in a
  separate worktree, never push it, and run the test. If nothing catches it, that is a
  finding.

A wrong answer blocks nothing. It shows what to explain better.

## When to read more

The digest leaves out **"Works — and how we know"**. The evidence for every claim is in
`registry/claims/`. Go read it when:

- you need to know *how* a capability was proven, not just that it was;
- you are about to claim something works, and want the artifact that showed it;
- the digest printed **DIGEST INCOMPLETE**. It names the records it couldn't
  read, so what they say is missing. Fix them first: `forge check` says how. **Do not read a short digest as good news** — that
  inference is what made the deleted `attention-report` skill useless for weeks.

## Ending a session

COLLABORATION.md §5: at the end of any session that changed something, change the records it
touched in `registry/claims/` and `registry/next.toml`, then run `forge render`. §4's
five-line change report is due in-session for each landed change (see `/change-report`).
Move the date in the title (`reviewed`) only after reading every claim. Until then the
digest keeps its staleness banner, and it should.
