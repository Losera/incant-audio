+++
claim = "A generated instrument patch went NaN during play"
state = "broken"
rank = 7
bugs = ["PF-074"]
+++

**Repro captured 2026-10-12** (`bench/repro/pf074/`) and it falsified every
internal hypothesis tested: `fi.resonlp`'s `a1 = 1/Q` NaN at `Q==0` is real on the bare DSP
(immediate, every time) but is shielded by `si.smoo` through the real `apvts`/`pushToFaust`
path at every timescale tried. `OutputGuard` **did** latch — confirmed engaging its limiter
correctly in `Report` policy (peak pinned at `kCeiling`) per ADR-020, not missed. Lead
explanation is now outside this codebase (REAPER session-local, precedented at
`docs/sessions/017-phase2-interactive-host.md:366`), pending a `FileLogger` capture --
**that capture already landed**, committed but unmerged on `.worktrees/pf074-filelogger`
(`2a8a6cc`). One confirmed-but-separate hardening gap the repro surfaced: `Resonance`/
`Cutoff` declaring `min = 0` is unguarded by any prompt rule, generator check, or host
floor (`ParamMap.h:130`) -- filed as **PF-085**, not fixed (a range decision, Tier 2).
`OfflineSynthRenderTest` is 184/0 on fixtures, so the original incident was a specific
patch under a specific runtime state, not a systemic gap.
