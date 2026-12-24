# Phase 4 — Installable & supportable builds

**Status:** Release-critical, **no longer blocked on the defects named below** · **Last reviewed:** 2026-11-18

> **Correction, 2026-11-18.** This file read "blocked" on PF-065 and PF-071 for 78 days after both closed. They closed **2026-09-01**, when a clean-machine rehearsal passed: a tarball installed into a scratch `HOME`, then REAPER, launcher-started, with no `PLUGINFORGE_*` environment and no hand-edited config — and generation worked. The remaining Phase 4 work below is real (platform matrix, toolchain pins, a clean-checkout Release smoke); the blocker this header named is not. `docs/phases/README.md`'s own rule applies — the phase files defer to `STATUS.md` and `docs/BUGS.md`, and this header had been contradicting both.

Part of the six-phase plan — see [`README.md`](README.md). Defers to `STATUS.md` and
`docs/BUGS.md`.

## What this phase proves

Installation and support become repeatable on a clean machine.

## Where it stands

Packaging exists; release proof does not. The runtime-discovery defects PF-065 and PF-071
are closed: ADR-032 v1 (PRs #42, #43) and the install layout (PR #45) landed, and the
clean-machine REAPER rehearsal passed on 2026-09-01.

## Evidence on record

- All-rights-reserved licensing notice in place; no open-source grant
  (`PLUGIN_HEALTH_PLAN.md` P0.1).
- CI now includes the four deterministic gates it was missing; the ladder-to-CI structural
  check requires every gate. Locally green; remote green is the completion bar
  (`PLUGIN_HEALTH_PLAN.md` P0.3).
- Distribution reality is documented and honest: Linux x86-64 VST3 and Standalone only; AU
  / Windows / signing / notarization are not implemented and not advertised
  (`docs/distribution.md`).

## Open work

- Clean-checkout Release smoke; supported-platform matrix; toolchain-range pins; a staged
  release artifact with licenses / hashes / provenance; a defined release-acceptance gate
  (`PLUGIN_HEALTH_PLAN.md` P1.1–P1.5).
- The Codex `feat/recommendation-mvp` branch edits the same `INTERFACE.md` wire contract —
  reconciliation is **ADR-033** (accepted with conditions 2026-08-31); the branch merges
  after the picker (PR #43) and a rebase.

## Done when

A clean machine can build or install the documented artifact; generation works from the
packaged runtime path with at least one supported provider; every public compatibility
choice is documented and versioned.

## Next action

Land the picker (PR #43), then a human runs the PF-071 launcher-DAW repro. In parallel: a
real `install.sh` for PF-065's install-layout half.
