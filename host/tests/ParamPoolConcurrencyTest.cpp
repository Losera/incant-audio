// ThreadSanitizer stress harness for ParamPool's double-buffer scheme
// (see the SUBTLE comments in Source/ParamPool.h/.cpp).
//
// This is a PAIR draft (per COLLABORATION.md -- ParamPool parameter handling is
// explicitly called out there as needing human verification) written to close a
// real gap: the activeLabels data race was fixed 2026-07-17 with zero
// execution-level verification since. This drives the REAL production object
// graph and REAL threading model rather than a synthetic mock:
//
//   - PluginForgeProcessor::loadFaustCode() -> FaustEngine::compile(), which
//     runs on its own detached std::thread and calls back into
//     ParamPool::remap() directly on THAT thread (confirmed by reading
//     FaustEngine.cpp -- the ".h" comment saying the callback runs "on the
//     message thread" is not what the implementation actually does; cb() is
//     called straight from the detached compile thread, right after the
//     atomic DSP-pointer swap). That's the real write side.
//   - A busy-loop thread here calls PluginForgeProcessor::processBlock()
//     repeatedly, which calls ParamPool::pushToFaust() every time -- the real
//     audio-thread read side.
//
// Build:  cmake --build build --target ParamPoolTsanTest
// Run:    TSAN_OPTIONS="halt_on_error=1" ./build/ParamPoolTsanTest_artefacts/.../ParamPoolTsanTest
// Pass:   prints "PASS" and exits 0.
// Fail:   ThreadSanitizer prints a "DATA RACE" report to stderr and the
//         process exits non-zero (halt_on_error=1 makes this deterministic).
//
// KNOWN LIMITATION (flagged, not solved here -- see the review note this harness
// ships with): FaustEngine::compile()'s background thread is detached, and
// nothing in production code exposes a way to wait for an in-flight compile to
// finish. This harness works around that with a fixed sleep after firing all
// compiles, sized generously for these deliberately tiny Faust programs. On a
// very slow machine a compile could still be mid-flight when main() returns and
// `processor` is destroyed, which would be a harness-induced race, not a
// production one -- please read this note before trusting a report from a run
// that finishes suspiciously fast.
//
// HISTORICAL FINDING -- NOW CLOSED (kept for provenance): early runs of this
// harness printed a large number of "ERROR : setParamValue 'x' not found" lines
// to stderr from Faust's own MapUI (faust/gui/MapUI.h). It was never a ParamPool
// bug -- ParamPool's double-buffer never fell over and TSan reported zero races.
// The symptom was isolated (2026-07-18 collaboration_log.md scratch probes) to a
// real TOCTOU in FaustEngine::activeUI: the `activeUI = std::move(newUI)` swap
// was guarded only by the `ready` flag, and pushToFaust()/setParamValue() checked
// `isReady()` once before iterating all 64 slots, so a concurrent read could land
// on a `MapUI` mid-move-assignment.
//
// That TOCTOU was fixed 2026-07-19 by the audioBusy drain guard
// (FaustEngine.h:115-126 enterAudio()/exitAudio(); FaustEngine.cpp:286-303:
// compile() stores ready=false then spins until audioBusy==0 before mutating
// activeDSP/activeUI, a seq_cst store->load handshake with enterAudio()). This
// harness, whose aggressive back-to-back compiles made the window common, is the
// verification: run 2026-07-23 printed ZERO "setParamValue not found" lines and
// ZERO TSan reports (grep counts, /tmp/tsan_out.txt). If that spam ever returns,
// the drain guard has regressed -- treat it as a real audio-thread bug, not
// harness noise.

#include "../Source/PluginProcessor.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

namespace
{
    constexpr int kCompileIterations = 20;
    constexpr int kAudioBlockSize    = 512;
    constexpr double kSampleRate     = 44100.0;

    // Two different tiny Faust programs, alternated, so remap() actually
    // changes the published param list/labels each time rather than
    // re-publishing an identical one -- a no-op remap wouldn't exercise the
    // double-buffer's write path meaningfully.
    const juce::String kProgramA =
        "import(\"stdfaust.lib\");"
        "g = hslider(\"gain\",0,-60,12,0.1) : ba.db2linear;"
        "process = _*g, _*g;";

    const juce::String kProgramB =
        "import(\"stdfaust.lib\");"
        "f = hslider(\"cutoff\",1000,20,20000,1);"
        "process = fi.lowpass(2,f), fi.lowpass(2,f);";
}

int main()
{
    // Verified live 2026-07-18 (first run of this harness): constructing/using a
    // juce::AudioProcessor from a plain console main() with no
    // juce::MessageManager/dispatch loop works — the run completes. Expected
    // side effects observed then and every run since: Timer/AsyncUpdater
    // assertion messages at startup and LeakedObjectDetector reports at
    // shutdown (no dispatch loop ever services or tears these down). Both are
    // harness noise, not product findings.
    PluginForgeProcessor processor;
    processor.prepareToPlay(kSampleRate, kAudioBlockSize);

    std::atomic<bool> stopAudioThread { false };

    // Audio-thread stand-in: hammer processBlock() (-> ParamPool::pushToFaust())
    // as fast as possible for the whole run.
    std::thread audioThread([&]
    {
        juce::AudioBuffer<float> buffer(2, kAudioBlockSize);
        juce::MidiBuffer midi;

        while (!stopAudioThread.load(std::memory_order_relaxed))
        {
            // Sound, not silence: the loudness meter skips silence.
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < kAudioBlockSize; ++i)
                    buffer.setSample(ch, i, (i / 64) % 2 == 0 ? 0.1f : -0.1f);
            processor.processBlock(buffer, midi);
        }
    });

    // Compile-thread stand-in: drive remap() repeatedly while the audio thread
    // hammers pushToFaust(), which is the concurrency the double-buffer exists
    // to survive.
    //
    // PACING IS LOAD-BEARING, and it was not always. Until 2026-07-22 every
    // loadFaustCode() spawned its own detached thread, so firing 20 back-to-back
    // produced 20 overlapping compiles. FaustEngine now runs ONE worker with a
    // single pending slot (newest wins), so an unpaced burst would be collapsed
    // into roughly two compiles -- the first, and whichever was queued last --
    // and this test would quietly stop testing anything. The gap is chosen to
    // exceed a single libfaust compile of these tiny programs so each iteration
    // is actually picked up.
    //
    // It switches the way the A/B strip does: each program comes back with its knobs
    // and gain, and between switches the loudness is read and the gain set, as the
    // editor's timer does (PluginEditor::matchLoudness).
    PluginForgeProcessor::Resume saved[2];
    saved[0].gain = 0.3f;
    float heard = 0.0f;
    for (int i = 0; i < kCompileIterations; ++i)
    {
        saved[1 - i % 2].values = processor.currentSlotValues();
        processor.loadFaustCode(i % 2 == 0 ? kProgramA : kProgramB, {}, PluginForgeProcessor::LoadMode::Fresh,
                                {}, {}, saved[i % 2]);
        for (int tick = 0; tick < 8; ++tick)
        {
            const auto now = processor.loudness();
            heard = juce::jmax(heard, now.heard);
            processor.setMatchGain(tick % 2 == 0 ? 0.5f : Loudness::gainToMatch(now, { now.in, now.out * 0.5f, now.heard }));
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
    }

    // Settle time for the final compile. No longer load-bearing for correctness:
    // ~PluginForgeProcessor calls FaustEngine::shutdown(), which joins the
    // worker, so no compile can outlive main() the way the detached threads
    // could -- that outliving is precisely what ThreadSanitizer caught in CI run
    // 29883556305 (race against JUCE's static-destructor teardown at exit).
    std::this_thread::sleep_for(std::chrono::seconds(2));

    stopAudioThread.store(true, std::memory_order_relaxed);
    audioThread.join();

    if (heard < Loudness::kEnough)
    {
        std::puts("FAIL: the loudness meter never heard anything, so its half of this test tested nothing.");
        return 1;
    }
    std::puts("PASS: ran to completion with no ThreadSanitizer report above this line.");
    return 0;
}
