# host/Source/ Contract — the audio-thread closure

`docs/audio_thread_example.md` predates 2026-08-03; re-derived from source.

## The closure (PluginProcessor.cpp, `processBlock`)
Everything the audio thread touches sits inside one bracket:
`faustEngine.enterAudio()` ... `pushToFaust` ... `faustEngine.process(buffer)`
... `outputGuard.process(buffer)` ... `faustEngine.exitAudio()`. No allocation, lock, log, or I/O
anywhere in this closure (`check_rt_safety.py` enforces it, but only by
NAME on 5 functions — FaustEngine.h says it cannot follow a call graph;
`OfflineRenderRtsanTest` follows calls, on the paths it runs).
`enterAudio()` false means a compile is mid-swap: input passes through
untouched, MIDI is DROPPED — SPECIFIED, not an accident.

Only `enterAudio()` decides. Nothing inside the bracket may look at `ready` again:
a swap lowers it while the block runs, and the block must still finish on the
old patch (PF-095).

## Compile-to-swap protocol (FaustEngine.cpp, `runCompile`)
Off the audio thread entirely — the compile worker. Seven steps: (1)
`ready=false` seq_cst — no NEW audio section may start; (2) spin-drain
`audioBusy` to 0 — waits out in-flight sections; (3) swap `activeDSP`; (3a)
publish `VoiceControls`; (3b) publish arity; (4) swap `MapUI`; (5) swap the
factory and call `cb()` — labels publish HERE, before ready; (6)
`ready=true` release; (7) delete the old DSP/factory. Steps 1-2 are a
Dekker store→load handshake with `enterAudio()` (FaustEngine.h) —
weaker than seq_cst lets both threads observe stale values.

`prepare()` lowers `ready` the same way for a new sample rate, under the same
`compileMutex`, and writes `sr` there too (PF-096). Nothing else lowers it: a
host that stops and starts expects its patch back (PF-094).

`host/tests/SwapModelTest.cpp` runs this protocol in every order, on the real
source files. It lists the rules it checks and what it can't see. A new step in
the swap needs a scenario there.

## Message-thread / audio-thread split
`PluginProcessor`'s meta state (`currentFaustSource`, `currentSlotIds`, …)
is `metaMutex`-guarded, NEVER touched by the audio thread. `ParamPool` is
double-buffered (`remap()`/`pushToFaust()`, ParamPool.cpp) so the compile
thread writes the INACTIVE buffer and release-publishes the index — no
lock on the read side. `OutputGuard::reset()`/`setRunawayPolicy()`,
`LoudnessMeter::reset()` and the write to `gainNow` run on
the compile thread ONLY inside the audioBusy-drained window (Step 5).
`prepareToPlay` calls `OutputGuard::reset()` too, inside its own
`enterAudio()` bracket, so the two can't overlap.

## Violations
- The audioBusy drain (`while (...) yield()`) is an unbounded spin
  from the compile thread's side — bounded in practice by "one audio
  callback", not by any timeout. UNTESTED under adversarial block sizes.
- `check_rt_safety.py` cannot see `OutputGuard::process` is reachable from
  `processBlock` via a member call — it scans by function NAME only.
