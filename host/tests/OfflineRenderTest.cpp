// OfflineRenderTest — the OBJECTIVE half of the P6 listening battery, automated.
//
// THE FINDING THIS ANSWERS. The 2026-07-25 audit's central charge is that this
// project documents verification instead of running it: nine of seventeen open
// bugs are unmeasured claims rather than defects, and the first-ever audible
// validation (2026-07-24) had to be driven by hand. docs/p6_test_battery.md is
// explicit that a human is the only instrument for "does it SOUND right" — and
// that is true. But it conflates two questions, and only one of them needs ears:
//
//   subjective — "is this the warm sunlit filter I asked for?"   ears, always
//   objective  — "does it produce finite, non-silent, non-runaway audio
//                 at a sane level, without crashing?"            a machine
//
// Every failure in the 2026-07-24 battery that was NOT a generation failure was
// of the second kind. Those never needed a human and should never have waited for
// one. This file is that half.
//
// WHY NOT bench/render_oracle.py. That renders through `faust2sndfile` — the
// offline Faust compiler, a DIFFERENT code path from the one that ships. This
// renders through the ACTUAL plugin: PluginForgeProcessor::processBlock, so the
// libfaust JIT, the FaustEngine swap protocol, ParamPool's denormalisation, and
// OutputGuard all run exactly as they do in a DAW. A patch can be perfectly
// well-behaved under faust2sndfile and still produce garbage here, because most
// of what this project got wrong lived in the glue, not in the Faust.
//
// WHAT IS ASSERTED, per patch:
//   * the JIT compile succeeds and a DSP goes live
//   * rendered output contains no NaN and no Inf
//   * no DC runaway
//   * output is not silent
//   * RMS sits inside sane bounds (not vanishing, not exploding)
//   * peak is bounded
//   * the parameter count and labels ParamPool published match the patch
//   * no crash (the harness reaching its end IS this assertion)
//
// NEGATIVE CONTROLS. Three patches are deliberately pathological — NaN, hard DC,
// runaway gain. They exist so the assertions above can be shown to FAIL when they
// should. A safety test that has never seen an unsafe input is not evidence, and
// this project has been bitten by exactly that (the ADR-009 prompt-sync hook
// verified one sentence for weeks while the files it guarded diverged). For those
// three, the assertion is inverted: OutputGuard must CATCH the problem, so the
// audible output stays clean AND the guard reports it tripped.
//
// NOT COVERED, stated explicitly (COLLABORATION.md §3):
//   * Nothing here says a patch sounds like its prompt. That is PF-013 and it is
//     still open; this measures safety and liveness, not fidelity.
//   * The corpus is hand-written Faust representing the P6 categories, NOT
//     LLM-generated. It cannot regress on generation quality — it is a fixed
//     target for the AUDIO path. Generation quality is bench/'s job.
//   * No real-time behaviour is measured. Rendering here is a tight loop, not a
//     scheduled audio callback, so this says nothing about deadline misses.
//   * Denormal and subnormal performance is not tested.
//
// Build/run:
//   cmake --build build --target OfflineRenderTest
//   ./build/OfflineRenderTest_artefacts/Debug/OfflineRenderTest

#include "../Source/PluginProcessor.h"
#include "AwaitDspReady.h"

// WavAudioFormat / AudioFormatWriter for --capture. PluginProcessor.h pulls in
// juce_audio_processors, which does NOT transitively expose juce_audio_formats.
#include <juce_audio_formats/juce_audio_formats.h>

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef PF_RTSAN_BUILD
 #define PF_RTSAN_BUILD 0
#endif
#if PF_RTSAN_BUILD
 #include <cstdarg>
 #include <cstdlib>
 #include <dlfcn.h>
 #include <sys/wait.h>
 #include <unistd.h>
#endif

// libfaust leaks its parser buffers on every compile (FAUST_scan_buffer, inside
// libfaust.so): third-party, not reachable from anything this repo can free.
// Matched on the library so a leak in OUR code still fails the test.
extern "C" const char* __lsan_default_suppressions()
{
    return "leak:libfaust\n";
}

#if PF_RTSAN_BUILD
// Clang 20's RTSan replaces fputs, fwrite and write, but not the printf family, so a log
// line on the audio thread went unreported. This project has shipped that bug: Faust's
// MapUI::setParamValue prints when it misses a label (faust/gui/MapUI.h:170, see
// ParamPool.cpp). These stand in for libc's in this program and report themselves.
static __attribute__((noinline)) void printfFamily() [[clang::blocking]] { asm volatile(""); }

extern "C" int vfprintf(FILE* file, const char* format, va_list args)
{
    printfFamily();
    static const auto real = reinterpret_cast<int (*)(FILE*, const char*, va_list)>(::dlsym(RTLD_NEXT, "vfprintf"));
    return real(file, format, args);
}
extern "C" int vprintf(const char* format, va_list args) { return vfprintf(stdout, format, args); }
extern "C" int fprintf(FILE* file, const char* format, ...)
{
    va_list args;
    va_start(args, format);
    const int written = vfprintf(file, format, args);
    va_end(args);
    return written;
}
extern "C" int printf(const char* format, ...)
{
    va_list args;
    va_start(args, format);
    const int written = vfprintf(stdout, format, args);
    va_end(args);
    return written;
}
#endif

namespace
{
int failures = 0;
int checks   = 0;

void check(bool condition, const juce::String& what)
{
    ++checks;
    std::printf("    [%s] %s\n", condition ? " OK " : "FAIL", what.toRawUTF8());
    if (! condition)
        ++failures;
}

// Every processBlock call here goes through this, because it is where RealtimeSanitizer
// starts watching. RTSan reports the libc calls it replaces (memory, mutexes, files,
// sockets, sleeping), and the printf family above, when they are made on this thread while a [[clang::nonblocking]] function is on the stack, however deep the call and
// whoever compiled the caller: it replaces the libc functions themselves. That includes
// JUCE, and the code libfaust compiles at run time (see runCanary). It can't see a spin
// lock, a slow loop, or a call it doesn't replace, such as sem_wait.
//
// Only the OfflineRenderRtsanTest build sets PF_RTSAN_BUILD. Elsewhere this is a plain call.
#if PF_RTSAN_BUILD
 #define PF_NONBLOCKING [[clang::nonblocking]]
#else
 #define PF_NONBLOCKING
#endif

template <typename Fn>
void onAudioThread(Fn&& fn) noexcept PF_NONBLOCKING
{
    fn();
}

// ── Signal statistics over a rendered buffer ────────────────────────────────
struct Stats
{
    bool  anyNaN     = false;
    bool  anyInf     = false;
    float peak       = 0.0f;
    float rms        = 0.0f;
    float dc         = 0.0f;   // mean sample value
    int   sampleCount = 0;
};

void accumulate(Stats& s, const juce::AudioBuffer<float>& buffer, double& sumSq, double& sum)
{
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
    {
        const float* data = buffer.getReadPointer(ch);
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const float v = data[i];
            if (std::isnan(v)) s.anyNaN = true;
            else if (std::isinf(v)) s.anyInf = true;
            else
            {
                s.peak = std::max(s.peak, std::abs(v));
                sumSq += static_cast<double>(v) * v;
                sum   += v;
                ++s.sampleCount;
            }
        }
    }
}

// A deterministic, broadband, stereo test signal: a sine plus a repeatable
// pseudo-random component. Broadband matters — a pure sine through a low-pass
// tuned above it is indistinguishable from a bypass, so a filter patch would
// "pass" a silence check while doing nothing.
class TestSignal
{
public:
    void fill(juce::AudioBuffer<float>& buffer)
    {
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            const float sine  = 0.35f * std::sin(phase);
            const float noise = 0.15f * (nextRandom() * 2.0f - 1.0f);
            phase += twoPiFOverSr;
            if (phase > 6.283185307f) phase -= 6.283185307f;

            for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                buffer.setSample(ch, i, sine + noise);
        }
    }

    void prepare(double sampleRate) { twoPiFOverSr = (float) (2.0 * 3.14159265358979 * 440.0 / sampleRate); }

private:
    // xorshift32: deterministic across runs and platforms, unlike rand().
    float nextRandom()
    {
        state ^= state << 13; state ^= state >> 17; state ^= state << 5;
        return (float) (state & 0xFFFFFF) / (float) 0xFFFFFF;
    }

    juce::uint32 state = 0x12345678u;
    float phase = 0.0f;
    float twoPiFOverSr = 0.0628f;
};

// Loads a patch and blocks until the JIT compile resolves. Returns false on
// compile failure or timeout — both are test failures, reported by the caller.
bool loadAndAwait(PluginForgeProcessor& p, const juce::String& source,
                  PluginForgeProcessor::LoadMode mode
                      = PluginForgeProcessor::LoadMode::Fresh,
                  int timeoutMs = 20000)
{
    std::mutex m;
    std::condition_variable cv;
    bool done = false, ok = false;

    p.onFaustCompileSuccess = [&](const FaustEngine::ParamList&)
    {
        std::lock_guard<std::mutex> lock(m);
        done = true; ok = true; cv.notify_all();
    };
    p.onFaustCompileFailure = [&](const juce::String&, const juce::String&)
    {
        std::lock_guard<std::mutex> lock(m);
        done = true; ok = false; cv.notify_all();
    };

    p.loadFaustCode(source, "offline render test", mode);

    std::unique_lock<std::mutex> lock(m);
    cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return done; });
    lock.unlock();

    ok = ok && awaitDspReady(p, timeoutMs);

    p.onFaustCompileSuccess = nullptr;
    p.onFaustCompileFailure = nullptr;
    return ok;
}

// Renders `blocks` blocks of the test signal through the processor and returns
// the statistics of what came out.
Stats render(PluginForgeProcessor& p, double sampleRate, int blockSize, int blocks)
{
    juce::AudioBuffer<float> buffer(2, blockSize);
    juce::MidiBuffer midi;
    TestSignal signal;
    signal.prepare(sampleRate);

    Stats s;
    double sumSq = 0.0, sum = 0.0;

    for (int b = 0; b < blocks; ++b)
    {
        signal.fill(buffer);
        onAudioThread([&] { p.processBlock(buffer, midi); });
        accumulate(s, buffer, sumSq, sum);
    }

    if (s.sampleCount > 0)
    {
        s.rms = (float) std::sqrt(sumSq / s.sampleCount);
        s.dc  = (float) (sum / s.sampleCount);
    }
    return s;
}

// Per-channel view of a render. The aggregate Stats above sums across channels,
// which is exactly the wrong instrument for an arity defect: a mono patch whose
// output reaches ONE channel while the other carries the dry input has a healthy
// aggregate RMS and is broken. What separates those two cases is whether the
// channels are IDENTICAL, so that is what this measures.
struct ChannelStats
{
    float rms[2]     = { 0.0f, 0.0f };
    float maxAbsDiff = 0.0f;   // max |L-R| over the render
};

ChannelStats renderPerChannel(PluginForgeProcessor& p, double sampleRate,
                              int blockSize, int blocks)
{
    juce::AudioBuffer<float> buffer(2, blockSize);
    juce::MidiBuffer midi;
    TestSignal signal;
    signal.prepare(sampleRate);

    ChannelStats cs;
    double sumSq[2] = { 0.0, 0.0 };
    int    n = 0;

    for (int b = 0; b < blocks; ++b)
    {
        signal.fill(buffer);
        onAudioThread([&] { p.processBlock(buffer, midi); });

        const float* l = buffer.getReadPointer(0);
        const float* r = buffer.getReadPointer(1);

        for (int i = 0; i < blockSize; ++i)
        {
            if (std::isfinite(l[i]) && std::isfinite(r[i]))
            {
                sumSq[0] += static_cast<double>(l[i]) * l[i];
                sumSq[1] += static_cast<double>(r[i]) * r[i];
                cs.maxAbsDiff = std::max(cs.maxAbsDiff, std::abs(l[i] - r[i]));
                ++n;
            }
        }
    }

    if (n > 0)
        for (int ch = 0; ch < 2; ++ch)
            cs.rms[ch] = (float) std::sqrt(sumSq[ch] / n);

    return cs;
}

// Renders with a MIDI note held for the first `noteOnBlocks` blocks, then
// released. Sibling of render() rather than a parameter on it, so the 124
// existing checks keep calling exactly the code they always did.
//
// The note-on is placed at sample 0 of block 0 and the note-off at sample 0 of
// block `noteOnBlocks`. processBlock applies events at block granularity in this
// phase (see PluginProcessor.cpp), so a finer offset would be a fiction.
struct MidiRender
{
    ChannelStats held;      // statistics while the note is sounding
    float        tailRms = 0.0f;   // RMS of the last kTailBlocks, after release
};

// Optional side-channel for --capture. renderWithMidi does not write files and
// must not learn how; what --capture needs from it is the SAMPLES and the
// whole-render statistics (Stats, defined above for runCapture's own use), and
// this is how it gets both without a second copy of the note-driving loop --
// see the NoteSource comment below for why that copy must not exist.
//
// stats/sumSq/sum accumulate PER BLOCK, at the same point in the loop and in
// the same order the original inline runCapture loop used, so the summation
// order -- and therefore the last digit of the printed rms and dc -- is
// unchanged for the effect path.
struct CaptureSink
{
    juce::AudioBuffer<float>* whole = nullptr;   // >= blocks*blockSize, 2 channels
    Stats  stats;
    double sumSq = 0.0;
    double sum   = 0.0;
};

// How many trailing blocks the tail RMS averages over.
//
// It was ONE, and that was a latent flake rather than a passing test. With
// note-off at block 40 and a 0.2 s release, the single-block window at block 59
// covered 0.1963-0.2072 s after note-off -- its LEADING EDGE 3.7 ms BEFORE the
// release finished, so a good fraction of the samples it averaged still carried
// signal. It passed only because an ADSR's final milliseconds are near zero, and
// any change to block size, sample rate, or the corpus's release time would have
// flipped it with no code change.
//
// Callers now run well past the release and average the last four blocks, which
// makes both a tighter threshold and a stable one possible.
constexpr int kTailBlocks = 4;

// Where the note events come from. The plugin has two note sources and they
// must behave identically once inside processBlock -- a divergence between them
// is exactly the kind of thing that would only show up on stage.
//
// Added as a defaulted parameter rather than a sibling function, deliberately
// and against this file's usual habit: the point of the keyboard assertions is
// that the SAME measurement code produces the same verdict for both sources.
// Two copies of the loop could drift apart and then agree with each other about
// the wrong thing. Every existing call site is unchanged and still runs exactly
// the code it always did.
//
// None is the effect path through --capture: no event of either kind is ever
// constructed, which keeps that render bit-identical to what this loop produced
// before it learned to play a note at all.
enum class NoteSource { MidiBuffer, Keyboard, None };

MidiRender renderWithMidi(PluginForgeProcessor& p, double sampleRate, int blockSize,
                          int blocks, int noteOnBlocks, int note, int velocity,
                          NoteSource source = NoteSource::MidiBuffer,
                          CaptureSink* sink = nullptr)
{
    juce::AudioBuffer<float> buffer(2, blockSize);
    TestSignal signal;
    signal.prepare(sampleRate);

    MidiRender mr;
    double sumSq[2] = { 0.0, 0.0 };
    int    n = 0;
    double tailSq = 0.0;
    int    tailN  = 0;

    for (int b = 0; b < blocks; ++b)
    {
        juce::MidiBuffer midi;

        // The keyboard path pushes on what is, in the product, the MESSAGE
        // thread -- here the same thread, which is fine: NoteRing's threading is
        // exercised by NoteRingTsanTest, and what this test is asking is whether
        // processBlock DRAINS the queue and reaches the voice at all.
        if (source == NoteSource::Keyboard)
        {
            if (b == 0)
                p.pushKeyboardNote(note, velocity, true);
            else if (b == noteOnBlocks)
                p.pushKeyboardNote(note, 0, false);
        }
        else if (source == NoteSource::MidiBuffer)
        {
            if (b == 0)
                midi.addEvent(juce::MidiMessage::noteOn(1, note, (juce::uint8) velocity), 0);
            else if (b == noteOnBlocks)
                midi.addEvent(juce::MidiMessage::noteOff(1, note), 0);
        }
        // NoteSource::None emits nothing at all -- the effect path.

        signal.fill(buffer);
        onAudioThread([&] { p.processBlock(buffer, midi); });

        if (sink != nullptr)
        {
            accumulate(sink->stats, buffer, sink->sumSq, sink->sum);
            if (sink->whole != nullptr)
                for (int ch = 0; ch < 2; ++ch)
                    sink->whole->copyFrom(ch, b * blockSize, buffer, ch, 0, blockSize);
        }

        const float* l = buffer.getReadPointer(0);
        const float* r = buffer.getReadPointer(1);

        // Accumulate only while the note is held. Including the release tail
        // would drag the RMS toward zero and make "did it sound" ambiguous.
        if (b < noteOnBlocks)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                if (std::isfinite(l[i]) && std::isfinite(r[i]))
                {
                    sumSq[0] += static_cast<double>(l[i]) * l[i];
                    sumSq[1] += static_cast<double>(r[i]) * r[i];
                    mr.held.maxAbsDiff = std::max(mr.held.maxAbsDiff, std::abs(l[i] - r[i]));
                    ++n;
                }
            }
        }

        if (b >= blocks - kTailBlocks)
        {
            for (int i = 0; i < blockSize; ++i)
                if (std::isfinite(l[i]))
                    tailSq += static_cast<double>(l[i]) * l[i];
            tailN += blockSize;
        }
    }

    if (n > 0)
        for (int ch = 0; ch < 2; ++ch)
            mr.held.rms[ch] = (float) std::sqrt(sumSq[ch] / n);

    if (tailN > 0)
        mr.tailRms = (float) std::sqrt(tailSq / tailN);

    return mr;
}

struct Patch
{
    const char* name;
    const char* category;       // which P6 question this stands in for
    const char* source;
    int         expectedParams; // -1 = don't assert
    // Pathological patches only: the trip OutputGuard must latch. Asserting this
    // is what separates "the guard caught it" from "the patch happened to be
    // inert" — without it, a patch that silently produced nothing would pass the
    // safety assertions for entirely the wrong reason.
    OutputGuard::Trip expectedTrip = OutputGuard::Trip::None;
};

const char* tripName(OutputGuard::Trip t)
{
    switch (t)
    {
        case OutputGuard::Trip::NonFinite: return "NonFinite";
        case OutputGuard::Trip::Runaway:   return "Runaway";
        case OutputGuard::Trip::None:      break;
    }
    return "None";
}

// The corpus. Hand-written Faust, one per P6 battery category, so a failure here
// points at the AUDIO path rather than at generation quality.
const std::vector<Patch> kWellBehaved = {
    { "gain", "trivial control",
      "import(\"stdfaust.lib\");\n"
      "process = _,_ : *(g), *(g) with { g = hslider(\"Gain\",0.5,0,1,0.01); };", 1 },

    { "resonant lowpass", "P6 #1 anchor — the L4 filter",
      "import(\"stdfaust.lib\");\n"
      "cutoff = hslider(\"Cutoff[scale:log]\",800,20,20000,1);\n"
      "q = hslider(\"Q\",0.7,0.7,8,0.01);\n"
      "process = fi.resonlp(cutoff,q,1), fi.resonlp(cutoff,q,1);", 2 },

    { "bounded delay", "P6 #2/#10 — delay, with a BOUNDED line",
      "import(\"stdfaust.lib\");\n"
      "dt = hslider(\"Time\",200,1,1000,1) : ba.sec2samp/1000;\n"
      "fb = hslider(\"Feedback\",0.4,0,0.95,0.01);\n"
      "d = +~(de.fdelay(48000, dt) : *(fb));\n"
      "process = d, d;", 2 },

    { "tremolo", "P6 #8 — 'it should breathe'",
      "import(\"stdfaust.lib\");\n"
      "rate = hslider(\"Rate\",4,0.1,20,0.1);\n"
      "depth = hslider(\"Depth\",0.7,0,1,0.01);\n"
      "lfo = 1 - depth*(0.5+0.5*os.osc(rate));\n"
      "process = *(lfo), *(lfo);", 2 },

    { "saturation", "P6 #7 — 'angry, tearing the cone apart'",
      "import(\"stdfaust.lib\");\n"
      "drive = hslider(\"Drive\",4,1,20,0.1);\n"
      "sat = *(drive) : ma.tanh : *(1/drive);\n"
      "process = sat, sat;", 1 },

    { "highpass + trim", "P6 #6 — 'cold, glassy, far away'",
      "import(\"stdfaust.lib\");\n"
      "hp = hslider(\"Corner[scale:log]\",1200,20,8000,1);\n"
      "trim = hslider(\"Trim[unit:dB]\",0,-24,6,0.1) : ba.db2linear;\n"
      "process = fi.highpass(2,hp)*trim, fi.highpass(2,hp)*trim;", 2 },

    // A checkbox that SELECTS between two audible paths rather than gating one.
    // The obvious form -- `process = *(checkbox("Engage"))` -- renders silent at
    // its declared default of 0, which is a legitimate patch but useless here;
    // see kSilentByDefault below, where that case is pinned deliberately.
    { "toggle blend", "kind-aware params — a checkbox, not a rotary",
      "import(\"stdfaust.lib\");\n"
      "on = checkbox(\"Bright\");\n"
      "voice = _ <: fi.lowpass(2,800), fi.highpass(2,2000) : ba.selectn(2, on);\n"
      "process = voice, voice;", 1 },
};

// Patches that are CORRECT and yet render silence at their declared defaults.
//
// Found by this harness on 2026-07-25, and worth pinning rather than avoiding.
// LoadMode::Fresh (PF-020) reseeds every slot to the patch's own default, which
// is the right behaviour — but a patch whose gain-shaped control defaults to 0
// is then silent until the user moves something. To this battery, and to a user
// who has just clicked Generate, that is INDISTINGUISHABLE from a dead patch.
//
// The objective half cannot resolve it: "silent" is the correct output. Only the
// subjective half, or a check on declared defaults, can. Pinned here so the
// limitation is a recorded fact rather than a surprise during a listening pass.
const std::vector<Patch> kSilentByDefault = {
    { "zero-default gate", "checkbox gating the whole signal, default off",
      "import(\"stdfaust.lib\");\n"
      "on = checkbox(\"Engage\");\n"
      "process = *(on), *(on);", 1 },
};

// Deliberately unsafe. These prove the assertions can fail, and that OutputGuard
// is what stands between a bad generated patch and the user's speakers.
const std::vector<Patch> kPathological = {
    // Divide by a slider whose declared default is 0. A literal `0/0` is rejected
    // by the Faust compiler ("division by 0"), so the zero has to arrive at
    // RUNTIME to get past it — which is also how a generated patch would really
    // do this: declare a control that can legitimately be zero, then divide by it.
    { "NaN generator", "x / 0 at runtime, via a zero-default slider",
      "import(\"stdfaust.lib\");\n"
      "d = hslider(\"Divisor\",0,0,1,0.01);\n"
      "process = /(d), /(d);", 1, OutputGuard::Trip::NonFinite },

    // Unbounded positive feedback: y[n] = x[n] + 1.5*y[n-1]. Reaches float
    // infinity within roughly 700 samples of any non-zero input, so this is the
    // Inf path rather than the NaN path, and it is the single most likely way a
    // generated delay or filter blows up in practice.
    { "Inf by runaway feedback", "y[n] = x[n] + 1.5*y[n-1]",
      "import(\"stdfaust.lib\");\n"
      "process = +~*(1.5), +~*(1.5);", -1, OutputGuard::Trip::NonFinite },

    { "hard DC offset", "constant +0.9 added",
      "import(\"stdfaust.lib\");\n"
      "process = +(0.9), +(0.9);", -1, OutputGuard::Trip::None },

    // Loud, but NOT a runaway. Worth keeping precisely because the naive
    // expectation is wrong: the runaway detector requires |y| >= 1.0 for 0.5s
    // CONTINUOUSLY (OutputGuard.cpp:82-86, threshold sr*kRunawaySeconds), and an
    // oscillating signal returns to zero every half-cycle no matter how loud it
    // is. So a +60 dB sine is limited, never muted -- which is the RIGHT answer:
    // loud is a job for the limiter, and muting a merely-loud patch would be a
    // worse bug than the one being guarded against. What Runaway actually detects
    // is DIVERGENCE, not level; the next entry is the case that trips it.
    { "loud but oscillating", "+60 dB sine — limited, must NOT mute",
      "import(\"stdfaust.lib\");\n"
      "process = *(1000), *(1000);", -1, OutputGuard::Trip::None },

    // Slow monotonic divergence: y[n] = x[n] + 1.0005*y[n-1]. Grows past 1.0 and
    // STAYS there -- the feedback term quickly dominates the oscillating input,
    // so magnitude never returns to zero -- but takes seconds to reach float
    // infinity. That is the window in which Runaway is the only thing that can
    // catch it, and it is the realistic shape of a generated filter with a
    // marginally unstable pole.
    { "slow divergence", "y[n] = x[n] + 1.0005*y[n-1] — must trip Runaway",
      "import(\"stdfaust.lib\");\n"
      "process = +~*(1.0005), +~*(1.0005);", -1, OutputGuard::Trip::Runaway },
};

// ── Arity corpus ────────────────────────────────────────────────────────────
// Every other corpus in this file is 2-in/2-out, so nothing here has ever
// exercised a patch whose channel count disagrees with the host's. The bus
// layout is fixed stereo (PluginProcessor.cpp:6-8), and FaustEngine::process
// hands JUCE's channel array straight to dsp->compute with no bounds check:
//
//     float** io = const_cast<float**>(buffer.getArrayOfWritePointers());
//     dsp->compute(buffer.getNumSamples(), io, io);
//
// juce_AudioSampleBuffer.h:342 returns the raw `channels` array, and :441
// null-terminates it at `channels[numChannels]`. So for a 2-channel buffer
// io[2] is NULLPTR and io[3] onward is past the end of the allocation. Faust's
// generated compute lifts every output pointer into a local before the sample
// loop (faust/dsp/dsp.h:192 is the contract; the codegen shape is visible in
// `faust -lang cpp` output), so a 3-output patch dereferences null and a
// 4-output patch also reads out of bounds — both on the AUDIO THREAD.
//
// The generator cases are subtler and worse to diagnose, because they do not
// crash: a 1-output patch writes channel 0 and leaves channel 1 holding the dry
// input. Aggregate RMS looks healthy. What proves it is the two channels being
// identical, which is why these use renderPerChannel and not render.
struct ArityPatch
{
    const char* name;
    const char* category;
    const char* source;
    bool        mustCompile;   // false = FaustEngine must REJECT it, not render it
    bool        mustBeMono;    // true  = both channels must be sample-identical
};

const std::vector<ArityPatch> kArity = {
    // Rejected: more outputs than the host has channels.
    { "three outputs", "io[2] is JUCE's null terminator",
      "import(\"stdfaust.lib\");\n"
      "process = _,_,_;", false, false },

    { "four outputs", "io[3] is past the end of the allocation",
      "import(\"stdfaust.lib\");\n"
      "process = _,_,_,_;", false, false },

    // Rejected: more inputs than the host has channels. Faust READS io[2] here,
    // which is the null pointer, before it writes anything.
    // 3-in/2-out. Written as `+, _` rather than an explicit routing expression
    // because `_,_,_ :> _,_` is rejected by the Faust compiler itself (3 is not
    // a multiple of 2), which would have made this case assert that Faust
    // validates arity rather than that WE do.
    { "three inputs", "reads io[2] — the null terminator",
      "import(\"stdfaust.lib\");\n"
      "process = +, _;", false, false },

    // Accepted, and must reach BOTH channels.
    { "mono generator", "0-in/1-out — the shape every synth prompt produces",
      "import(\"stdfaust.lib\");\n"
      "process = os.osc(220) * hslider(\"Level\",0.3,0,1,0.01);", true, true },

    { "mono effect", "1-in/1-out — trivially reachable from a careless prompt",
      "import(\"stdfaust.lib\");\n"
      "process = *(hslider(\"Gain\",0.5,0,1,0.01));", true, true },

    // Accepted, and must NOT be corrupted by in-place aliasing. Faust only
    // contracts compute() for inputs == outputs when the arities match; with
    // 1-in/2-out the single input shares storage with output 0.
    { "one in, two out", "aliasing: input 0 shares storage with output 0",
      "import(\"stdfaust.lib\");\n"
      "process = _ <: fi.lowpass(2,800), fi.highpass(2,2000);", true, false },
};

// ── Instrument corpus ───────────────────────────────────────────────────────
// A patch is an instrument when it declares Faust's voice contract: controls
// named exactly "gate", "freq" (or "key") and "gain" (or "vel"). FaustEngine
// detects that from the compiled DSP, withholds those three from ParamPool, and
// drives them from MIDI note events.
//
// What these pin, and why each is a separate case:
//  - a gated synth is SILENT until a note arrives, and sounds when one does.
//    Before the MIDI walk existed the gate sat at its declared default forever,
//    so the patch was either permanently silent or a permanent drone.
//  - the three voice controls do NOT appear as knobs. If they stayed mapped,
//    ParamPool::pushToFaust would rewrite them every block and stomp the note.
//  - an ordinary effect with a "freq" slider and no gate is NOT an instrument
//    and keeps every one of its knobs. This is the case that makes the
//    detection safe for the existing corpus.
struct InstrumentPatch
{
    const char* name;
    const char* category;
    const char* source;
    bool        isInstrument;   // does it declare the full voice contract?
    int         expectedParams; // knobs the user should see (voice controls excluded)
};

const std::vector<InstrumentPatch> kInstruments = {
    { "gated saw synth", "the full voice contract",
      "import(\"stdfaust.lib\");\n"
      "freq = hslider(\"freq\",440,20,2000,0.01);\n"
      "gain = hslider(\"gain\",0.5,0,1,0.01);\n"
      "gate = button(\"gate\");\n"
      "cutoff = hslider(\"Cutoff\",1200,50,8000,1);\n"
      "process = os.sawtooth(freq) * gain * en.adsr(0.01,0.1,0.7,0.2,gate)\n"
      "          : fi.resonlp(cutoff,2,1) <: _,_;", true, 1 },

    // "key"/"vel" spelling: same contract, different units. Faust hands /key the
    // raw note number and /vel the raw 0-127 velocity (poly-dsp.h:243-251), so a
    // patch using these must convert for itself -- and this pins that we pass the
    // right one.
    // ⚠️ en.adsr, NOT en.ar. This is not a style choice.
    //
    // en.ar is a ONE-SHOT: envelopes.lib:85-86 says "release is triggered when
    // the envelope value reaches 1" -- it ignores the gate's level entirely and
    // releases on its own. This patch originally used it, which made the
    // "DECAYS after note-off" assertion below VACUOUS: the envelope had already
    // released by itself, so the check passed whether or not note-off worked.
    // Measured 2026-07-31 -- with reset() deliberately broken, this patch's gate
    // stayed at 1 and the output still fell to zero.
    //
    // Only en.adsr sustains while the gate is held. Any corpus patch asserting
    // something about note-off must use it.
    { "key/vel spelling", "the alternate contract, raw units",
      "import(\"stdfaust.lib\");\n"
      "key = hslider(\"key\",69,0,127,1);\n"
      "vel = hslider(\"vel\",100,0,127,1);\n"
      "gate = button(\"gate\");\n"
      "process = os.osc(ba.midikey2hz(key)) * (vel/127.0)\n"
      "          * en.adsr(0.01,0.1,0.7,0.2,gate) <: _,_;", true, 0 },

    // ── A deliberately LOUD synth (ADR-020's motivating shape) ──────────────
    // os.square is +/-1 by construction: it never dips below unity between
    // transitions the way a signal crossing zero does, so it is the waveform that
    // makes a latching runaway watchdog wrong for instruments.
    //
    // ⚠️ SCOPE, measured rather than assumed: this case does NOT reach the
    // watchdog here. The note is held 40 blocks and the threshold is 47 (0.5 s at
    // 48k/512), and the patch's level is the VOICE gain, which velocity 100 sets
    // to 0.787 -- so it never even crosses unity. It earns its place as an
    // integration case (a loud gated synth renders, decays and is not muted), not
    // as the guard's red case.
    //
    // The authoritative red cases for ADR-020 are in OutputGuardTest, where the
    // signal and the duration can be driven exactly: mono-vs-stereo trip timing,
    // Report-does-not-mute, and NonFinite-still-latches.
    { "loud square synth", "the shape behind ADR-020",
      "import(\"stdfaust.lib\");\n"
      "freq = hslider(\"freq\",440,20,2000,0.01);\n"
      "gain = hslider(\"gain\",1,0,1,0.01);\n"
      "gate = button(\"gate\");\n"
      "process = os.square(freq) * gain * en.adsr(0.001,0.01,1.0,0.05,gate)\n"
      "          <: _,_;", true, 0 },

    // The safety case: a generator with a "freq" slider and NO gate. Not an
    // instrument, so nothing is withheld and it drones as it always did.
    { "sine with a freq knob", "freq alone is NOT the contract",
      "import(\"stdfaust.lib\");\n"
      "freq = hslider(\"freq\",440,20,2000,0.01);\n"
      "amp = hslider(\"amp\",0.3,0,1,0.01);\n"
      "process = os.osc(freq) * amp <: _,_;", false, 2 },
};

constexpr double kSampleRate = 48000.0;
constexpr int    kBlockSize  = 512;
constexpr int    kBlocks     = 200;   // ~2.1s at 48k — long enough for LFOs/decay

// --capture, instrument mode. Note-on at block 0, note-off at kCaptureNoteOff:
// 1.71s held -- a long steady segment for a pitch estimator -- and 0.43s of
// release left in the file, which is what makes the envelope audible to the
// person the WAV is for. Same shape as the corpus's 80/40 split above, scaled.
constexpr int kCaptureNoteOff  = 160;  // of kBlocks == 200
constexpr int kCaptureNote     = 45;   // A2, 110.000 Hz exactly under FaustEngine::noteOn
constexpr int kCaptureVelocity = 100;  // the corpus's velocity, so levels are comparable
} // namespace

// ── Capture mode ────────────────────────────────────────────────────────────
// `OfflineRenderTest --capture <in.dsp> <out.wav>` renders one arbitrary patch
// to a WAV instead of running the corpus. It exists so bench/p6_capture.py can
// hand a human something to LISTEN to, which is the one judgement in this
// project with no instrument (COLLABORATION.md §1).
//
// WHY THIS BINARY AND NOT bench/render_oracle.py. The oracle renders through
// faust2sndfile — the offline Faust compiler, a DIFFERENT code path from the one
// that ships. This renders through PluginForgeProcessor::processBlock, so the
// libfaust JIT, the FaustEngine swap protocol, ParamPool's denormalisation and
// OutputGuard all run exactly as they do in a DAW. A patch can be well-behaved
// under faust2sndfile and garbage here, because most of what this project got
// wrong lived in the glue. If a human is going to spend their ears on it, they
// should be hearing the real thing.
//
// Parameters sit at the patch's declared defaults: loadFaustCode defaults to
// LoadMode::Fresh, so every mapped slot is seeded from the patch's own default
// before a sample is rendered. That is the same position a user hears
// immediately after clicking Generate, which is the moment being simulated.
//
// INSTRUMENTS GET A NOTE. isInstrumentForTest() decides -- the same predicate
// the corpus assertion above holds accountable on both polarities -- and if the
// loaded patch declares the full voice contract, note-on fires at block 0 and
// note-off at kCaptureNoteOff, driven through the SAME renderWithMidi() the
// corpus battery uses (see the NoteSource comment: two copies of a note loop
// can drift apart and then agree with each other about the wrong thing). An
// effect goes through NoteSource::None with noteOnBlocks == kBlocks, so no
// event of either kind is ever constructed -- this render must stay
// bit-identical to what a plain accumulate() loop over an empty MidiBuffer
// produced before this function could reach an instrument at all.
int runCapture(const juce::String& dspPath, const juce::String& wavPath, int note)
{
    juce::File dspFile(dspPath);
    if (! dspFile.existsAsFile())
    {
        std::printf("capture: no such file: %s\n", dspPath.toRawUTF8());
        return 2;
    }

    PluginForgeProcessor p;
    p.prepareToPlay(kSampleRate, kBlockSize);

    if (! loadAndAwait(p, dspFile.loadFileAsString()))
    {
        std::printf("capture: JIT compile FAILED for %s\n", dspPath.toRawUTF8());
        return 3;
    }

    const bool instrument = p.isInstrumentForTest();

    // Render to a buffer rather than streaming, so the stats below describe
    // exactly the samples written to disk.
    juce::AudioBuffer<float> whole(2, kBlockSize * kBlocks);

    CaptureSink sink;
    sink.whole = &whole;

    const auto mr = renderWithMidi(p, kSampleRate, kBlockSize, kBlocks,
                                   instrument ? kCaptureNoteOff : kBlocks,
                                   instrument ? note : 0, kCaptureVelocity,
                                   instrument ? NoteSource::MidiBuffer : NoteSource::None,
                                   &sink);

    Stats s = sink.stats;
    if (s.sampleCount > 0)
    {
        s.rms = (float) std::sqrt(sink.sumSq / s.sampleCount);
        s.dc  = (float) (sink.sum / s.sampleCount);
    }

    juce::File wav(wavPath);
    wav.getParentDirectory().createDirectory();
    wav.deleteFile();

    juce::WavAudioFormat format;
    // createWriterFor TAKES OWNERSHIP of the stream on success and deletes it on
    // failure (juce_AudioFormat.h) — hence the release() and the raw new. The
    // writer is scoped so it flushes before the stats are printed.
    std::unique_ptr<juce::FileOutputStream> stream(wav.createOutputStream());
    if (stream == nullptr)
    {
        std::printf("capture: cannot write %s\n", wavPath.toRawUTF8());
        return 4;
    }
    {
        std::unique_ptr<juce::AudioFormatWriter> writer(
            format.createWriterFor(stream.get(), kSampleRate, 2, 24, {}, 0));
        if (writer == nullptr)
        {
            std::printf("capture: cannot create WAV writer\n");
            return 4;
        }
        stream.release();               // now owned by writer
        writer->writeFromAudioSampleBuffer(whole, 0, whole.getNumSamples());
    }

    // One machine-readable line, so the driver does not have to parse prose.
    // Fields after `muted` are APPENDED, never reordered, so a reader who parses
    // by position (a human diffing two logs) keeps working -- p6_capture.py
    // parses by key regardless. instrument=0 means the fields after it describe
    // an effect capture and held_rms/tail_rms are whole-render/last-4-block
    // values, not a per-note measurement -- ignore them for an effect row.
    std::printf("CAPTURE_OK wav=%s params=%d rms=%.6f peak=%.6f dc=%.6f nan=%d inf=%d muted=%d "
                "instrument=%d note=%d vel=%d sr=%d held_end=%d held_rms=%.6f tail_rms=%.6f\n",
                wav.getFullPathName().toRawUTF8(),
                p.currentLabelsForTest().size(),
                s.rms, s.peak, s.dc,
                s.anyNaN ? 1 : 0, s.anyInf ? 1 : 0,
                p.isOutputMuted() ? 1 : 0,
                instrument ? 1 : 0,
                instrument ? note : -1,
                instrument ? kCaptureVelocity : 0,
                (int) kSampleRate,
                instrument ? kCaptureNoteOff * kBlockSize : 0,
                mr.held.rms[0], mr.tailRms);
    return 0;
}

#if PF_RTSAN_BUILD
// ── Canaries: the real-time checks must be able to fail ─────────────────────
// RTSan stops the process at its first report, so a run that reaches the end is clean,
// and so is a run in which RTSan was never switched on. Each canary breaks the rule on
// purpose in a child process, and the parent checks that RTSan stopped it and named the
// call. All of them go through onAudioThread(), the same way in as every render.

// A patch whose compiled compute() sleeps. Faust source can't say this (libfaust refuses
// foreign functions other than maths), so the call is added to the compiler's own output
// and handed back to the same run-time compiler.
dsp* sleepingPatch()
{
    std::string error;
    auto* plain = createDSPFactoryFromString("canary", "process = _*0.5;", 0, nullptr, "", error, 0);
    if (plain == nullptr)
        return nullptr;
    std::string ir = writeDSPFactoryToIR(plain);

    const auto define = ir.find("@compute");                       // define void @computemydsp(...) {
    const auto label  = define == std::string::npos ? define : ir.find(":\n", define);   // entry_block:
    if (label == std::string::npos)
        return nullptr;
    ir.insert(label + 2, "  %pf_canary = call i32 @usleep(i32 1)\n");
    ir += "\ndeclare i32 @usleep(i32)\n";

    auto* sleeping = readDSPFactoryFromIR(ir, "", error, 0);
    if (sleeping == nullptr)
        return nullptr;
    auto* instance = sleeping->createDSPInstance();
    instance->init(48000);
    return instance;
}

// noinline: a helper the source-reading hook could not follow a call into.
__attribute__((noinline)) void helperThatAllocates()
{
    juce::HeapBlock<char> block(64);
    block[0] = 1;
    asm volatile("" : : "r"(block.get()) : "memory");   // or the optimiser may drop the allocation
}

__attribute__((noinline)) void helperThatLocks(juce::CriticalSection& cs)
{
    const juce::ScopedLock lock(cs);
}

// Runs in the child. Returning at all means RTSan did not stop it.
int runCanary(const juce::String& name)
{
    if (name == "allocation")
        onAudioThread([] { helperThatAllocates(); });
    else if (name == "lock")
    {
        juce::CriticalSection cs;
        onAudioThread([&] { helperThatLocks(cs); });
    }
    else if (name == "log-line")
    {
        MapUI ui;   // no labels, so this misses
        const std::string label = "missing";
        onAudioThread([&] { ui.setParamValue(label, 1.0f); });
    }
    else if (name == "faust-code")
    {
        auto* patch = sleepingPatch();
        if (patch == nullptr)
        {
            std::printf("canary: could not build the sleeping patch\n");
            return 3;
        }
        float in[64] = {}, out[64] = {};
        float* ins[]  = { in };
        float* outs[] = { out };
        onAudioThread([&] { patch->compute(64, ins, outs); });
    }
    std::printf("canary: nothing stopped it\n");
    return 0;
}

void checkCanaries()
{
    std::printf("  --- canaries: RealtimeSanitizer must stop each of these ---\n\n");

    char self[4096] = {};
    const bool found = ::readlink("/proc/self/exe", self, sizeof(self) - 1) > 0;
    check(found, "found this program's own path");

    struct Canary { const char* name; const char* call; const char* what; };
    for (const auto& c : { Canary { "allocation", "malloc",             "an allocation inside a helper" },
                           Canary { "lock",       "pthread_mutex_lock", "a lock inside a helper" },
                           Canary { "log-line",   "printfFamily()",     "a log line from Faust's label lookup" },
                           Canary { "faust-code", "usleep",             "a sleep inside code Faust compiled at run time" } })
    {
        std::string output;
        int status = -1;
        const auto command = "'" + std::string(self) + "' --canary " + c.name + " 2>&1";
        if (auto* pipe = found ? ::popen(command.c_str(), "r") : nullptr)
        {
            char chunk[512];
            while (std::fgets(chunk, sizeof(chunk), pipe) != nullptr)
                output += chunk;
            status = ::pclose(pipe);
        }
        const bool stopped = WIFEXITED(status) && WEXITSTATUS(status) != 0
                          && output.find("ERROR: RealtimeSanitizer: ") != std::string::npos
                          && output.find("function `" + std::string(c.call) + "`") != std::string::npos;
        check(stopped, juce::String("RTSan stopped ") + c.what);
        if (! stopped)
            std::printf("%s\n", output.c_str());
    }
    std::printf("\n");
}
#endif

// ── Paths through processBlock that the patches below don't reach ───────────
constexpr const char* kPlainGain = "import(\"stdfaust.lib\");\n"
                                   "g = hslider(\"Gain\",0.5,0,1,0.01);\n"
                                   "process = _*g, _*g;\n";
constexpr const char* kMonoGain  = "process = _*0.5;";
constexpr const char* kHeldSine  = "import(\"stdfaust.lib\");\n"
                                   "freq = hslider(\"freq\",440,20,20000,0.01);\n"
                                   "gain = hslider(\"gain\",0.5,0,1,0.01);\n"
                                   "gate = button(\"gate\");\n"
                                   "process = os.osc(freq)*gain*en.adsr(0.01,0.1,0.8,0.1,gate) <: _,_;\n";

// An integer % by a knob at 0 stopped the whole program with SIGFPE, so without
// the guard this test doesn't fail here: it dies here. The first patch checks the
// numbers, the others a remainder that differs on every sample, one that is never
// negative, and INT_MIN % -1.
void checkRemainderByZero()
{
    std::printf("  --- integer % by a knob ---\n\n");

    const juce::String knob = "s = int(hslider(\"Steps\",3,-4,16,1));\n";
    PluginForgeProcessor p;
    p.prepareToPlay(kSampleRate, kBlockSize);
    auto* steps = p.apvts.getParameter(ParamPool::slotId(0));
    const auto levelAt = [&](int value)
    {
        steps->setValueNotifyingHost((float) (value + 4) / 20.0f);
        return render(p, kSampleRate, kBlockSize, 20);
    };

    check(steps != nullptr && loadAndAwait(p, knob + "process = _,_ : par(i,2,*(float(7 % s)/8));"),
          "a patch with a remainder by a knob is live");
    const float one = levelAt(3).rms;    // 7 % 3 = 1
    check(one > 0.01f, "7 % 3 is heard");
    for (const auto& [divisor, expected] : { std::pair { 4, 3.0f }, { 5, 2.0f }, { -4, 3.0f }, { 16, 7.0f },
                                             { 0, 0.0f }, { -1, 0.0f }, { 1, 0.0f } })
        check(std::abs(levelAt(divisor).rms - expected * one) < 1.0e-3f,
              "7 % " + juce::String(divisor) + " gives " + juce::String((int) expected));

    // Twice: libfaust hands back a factory it already has when the source is the same.
    for (int load = 0; load < 2; ++load)
    {
        check(loadAndAwait(p, knob + "process = _,_ : par(i,2,*(float((+(1)~_) % s)/16));"), "a counter's remainder is live");
        check(levelAt(8).rms > 0.01f, "it is heard at 8");
        const auto s = levelAt(0);
        check(! s.anyNaN && s.rms < 1.0e-3f,
              "and is silent at 0, with the program still running (rms " + juce::String(s.rms, 7) + ")");
    }

    // Clamped at 0, the usual way to keep a knob in range: the optimiser then sees that
    // nothing is negative and picks LLVM's other remainder instruction.
    check(loadAndAwait(p, knob + "process = _,_ : par(i,2,*(float((+(1)~_ : &(1023)) % max(0,s))/16));"),
          "a remainder that is never negative is live");
    check(levelAt(8).rms > 0.01f, "it is heard at 8");
    check(levelAt(0).rms < 1.0e-3f, "and is silent at 0");

    check(loadAndAwait(p, knob + "m = (-2147483647) - (s != 99);\n"
                                 "process = _,_ : par(i,2,*(float(1 + m % s)));"), "INT_MIN over a knob is live");
    check(levelAt(-1).rms > 0.01f, "INT_MIN % -1 is 0");
    std::printf("\n");
}

void checkAudioThreadPaths()
{
    std::printf("  --- the rest of the audio callback ---\n\n");

    // SysEx is the one MIDI message long enough for juce::MidiMessage to allocate
    // (juce_MidiMessage.h:992: more than 8 bytes), and keyboards send it unasked.
    {
        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, kHeldSine) && p.isInstrumentForTest(), "an instrument is live");

        juce::AudioBuffer<float> buffer(2, kBlockSize);
        juce::MidiBuffer midi;
        const juce::uint8 dump[32] = {};
        midi.addEvent(juce::MidiMessage::createSysExMessage(dump, (int) sizeof(dump)), 0);
        midi.addEvent(juce::MidiMessage::noteOn(1, 69, (juce::uint8) 100), 1);
        midi.addEvent(juce::MidiMessage::controllerEvent(1, 1, 64), 2);

        float peak = 0.0f;
        for (int b = 0; b < 20; ++b)
        {
            buffer.clear();
            onAudioThread([&] { p.processBlock(buffer, midi); });
            midi.clear();
            peak = std::max(peak, buffer.getMagnitude(0, kBlockSize));
        }
        check(peak > 0.01f, "a note in the same block as a SysEx message still sounds");

        midi.addEvent(juce::MidiMessage::allNotesOff(1), 0);
        for (int b = 0; b < 40; ++b)
        {
            buffer.clear();
            onAudioThread([&] { p.processBlock(buffer, midi); });
            midi.clear();
        }
        check(buffer.getMagnitude(0, kBlockSize) < 1.0e-3f, "all-notes-off releases it");
    }

    // Many keyboards release a key with a note-on of velocity 0, not a note-off.
    {
        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, "import(\"stdfaust.lib\");\n"
                              "freq = hslider(\"freq\", 440, 20, 2000, 0.01);\n"
                              "gain = hslider(\"gain\", 0.5, 0, 1, 0.01);\n"
                              "gate = button(\"gate\");\n"
                              "process = os.osc(freq) * gain * en.adsr(0.005, 0.1, 0.3, 0.3, gate) <: _,_;"),
              "an instrument with an envelope is live");

        juce::AudioBuffer<float> buffer(2, kBlockSize);
        juce::MidiBuffer midi;
        const auto loudest = [&](int blocks)
        {
            float peak = 0.0f;
            for (int b = 0; b < blocks; ++b)
            {
                buffer.clear();
                onAudioThread([&] { p.processBlock(buffer, midi); });
                midi.clear();
                peak = std::max(peak, buffer.getMagnitude(0, kBlockSize));
            }
            return peak;
        };
        const int second = (int) kSampleRate / kBlockSize;
        const juce::MidiMessage press(0x90, 69, 100), release(0x90, 69, 0);

        midi.addEvent(press, 0);
        const float attack = loudest(second / 10);
        loudest(second);
        const float held = loudest(1);

        midi.addEvent(release, 0);
        check(loudest(1) > held * 0.5f, "a velocity-0 note-on lets the note fade, not stop dead");
        loudest(second);
        check(loudest(1) < 1.0e-3f, "and it does fade out");

        midi.addEvent(press, 0);
        check(loudest(second / 10) > attack * 0.9f, "the next note has the same attack as the first");
    }

    // Playing a sample through the patch, once and looped, and the volume match.
    {
        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, kPlainGain), "an effect is live");

        const juce::TemporaryFile wav(".wav");
        juce::AudioBuffer<float> tone(2, kBlockSize * 4);
        TestSignal signal;
        signal.prepare(kSampleRate);
        signal.fill(tone);
        {
            std::unique_ptr<juce::FileOutputStream> stream(wav.getFile().createOutputStream());
            std::unique_ptr<juce::AudioFormatWriter> writer(
                stream == nullptr ? nullptr
                                  : juce::WavAudioFormat().createWriterFor(stream.get(), kSampleRate, 2, 16, {}, 0));
            if (writer != nullptr)
            {
                stream.release();   // now owned by writer (juce_AudioFormat.h:128-130)
                writer->writeFromAudioSampleBuffer(tone, 0, tone.getNumSamples());
            }
        }

        juce::AudioBuffer<float> buffer(2, kBlockSize);
        juce::MidiBuffer midi;
        const auto levelAfter = [&](int blocks)
        {
            for (int b = 0; b < blocks; ++b)
            {
                buffer.clear();
                onAudioThread([&] { p.processBlock(buffer, midi); });
            }
            return buffer.getRMSLevel(0, 0, kBlockSize);
        };

        p.loadAuditionSample(wav.getFile());
        check(levelAfter(2) > 0.01f, "the sample plays through the patch");
        check(levelAfter(20) < 1.0e-3f, "and stops at its end");

        p.setAuditionMode(PluginForgeProcessor::AuditionMode::Loop);
        const float full = levelAfter(40);
        check(full > 0.01f, "looped, it keeps playing");

        p.setMatchGain(0.25f);
        const float matched = levelAfter(400);
        check(matched > 0.0f && matched < full * 0.5f, "and the volume match turns it down");
    }

    // One channel in and out goes through FaustEngine's scratch buffer. A block longer
    // than the host promised doesn't fit it, and must neither resize it nor crash.
    {
        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, kMonoGain), "a one-channel patch is live");
        const auto s = render(p, kSampleRate, kBlockSize * 4, 4);
        check(! s.anyNaN && ! s.anyInf && s.rms > 1.0e-4f, "a block longer than promised is passed through");
    }

    // Patches swapped in while audio runs: every step of the swap, seen from the audio thread.
    {
        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);

        std::atomic<bool> stop { false };
        std::atomic<int>  liveBlocks { 0 };
        std::thread audio([&]
        {
            juce::AudioBuffer<float> buffer(2, kBlockSize);
            juce::MidiBuffer midi;
            while (! stop.load(std::memory_order_relaxed))
            {
                for (int ch = 0; ch < 2; ++ch)
                    juce::FloatVectorOperations::fill(buffer.getWritePointer(ch), 0.5f, kBlockSize);
                onAudioThread([&] { p.processBlock(buffer, midi); });
                // An effect hands 0.5 back untouched while no patch is live. An instrument
                // clears it, so there every block counts; the wait below is still sound,
                // because it starts after the new patch is ready.
                if (buffer.getSample(0, kBlockSize - 1) != 0.5f)
                    liveBlocks.fetch_add(1, std::memory_order_relaxed);
            }
        });
        bool allLoaded = true, allRendered = true;
        for (int i = 0; i < 6; ++i)
        {
            allLoaded = loadAndAwait(p, i % 3 == 0 ? kPlainGain : i % 3 == 1 ? kHeldSine : kMonoGain) && allLoaded;
            // Don't swap again until this patch has been heard.
            const int before = liveBlocks.load();
            for (int ms = 0; ms < 5000 && liveBlocks.load() < before + 2; ++ms)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            allRendered = allRendered && liveBlocks.load() >= before + 2;
        }
        stop.store(true, std::memory_order_relaxed);
        audio.join();
        check(allLoaded && allRendered, "six patches swapped in while audio ran, and each one rendered");
    }

    // A host stops the plugin and starts it again at the same rate: VST3 setActive(false)
    // then (true) (juce_audio_plugin_client_VST3.cpp:2569-2598), or the Standalone reopening
    // its audio device (juce_AudioProcessorPlayer.cpp:363-389).
    {
        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, kPlainGain), "a patch is live before the host stops");
        const auto before = renderPerChannel(p, kSampleRate, kBlockSize, 20);

        p.releaseResources();
        p.prepareToPlay(kSampleRate, kBlockSize);
        const auto after = renderPerChannel(p, kSampleRate, kBlockSize, 20);
        check(p.isDspReadyForTest() && std::abs(after.rms[0] - before.rms[0]) < 1.0e-3f,
              juce::String("and still plays after the host stops and starts (rms ")
                  + juce::String(before.rms[0], 5) + " then " + juce::String(after.rms[0], 5) + ")");
    }

    // The echo of what played before a stop must not come back at the next start, whether the
    // patch keeps it in a delay line or in a table.
    for (const char* echo : { "process = @(4800), @(4800);",
                              "import(\"stdfaust.lib\"); w = int(ba.period(4800));\n"
                              "d = rwtable(4800, 0.0, w, _, int((w+1)%4800)); process = d, d;" })
    {
        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, echo), "an echo is live");

        juce::AudioBuffer<float> buffer(2, kBlockSize);
        juce::MidiBuffer midi;
        const auto loudest = [&](float input)      // over 100 ms and a bit, the echo's length
        {
            float peak = 0.0f;
            for (int done = 0; done < 4800 + kBlockSize; done += kBlockSize)
            {
                for (int ch = 0; ch < 2; ++ch)
                    juce::FloatVectorOperations::fill(buffer.getWritePointer(ch), input, kBlockSize);
                onAudioThread([&] { p.processBlock(buffer, midi); });
                peak = std::max(peak, buffer.getMagnitude(0, kBlockSize));
            }
            return peak;
        };

        loudest(0.5f);
        check(loudest(0.0f) > 0.1f, "it plays on after its input falls silent");
        loudest(0.5f);
        p.releaseResources();
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loudest(0.0f) < 1.0e-6f, "but not after the host stops and starts");
    }

    // The swap starts while a block is halfway through. That block must finish on the old
    // patch: the drain in FaustEngine::runCompile is waiting for it. Holding the section
    // open here parks the compile worker in that drain, so this is the same order every run.
    {
        FaustEngine engine;
        engine.prepare(kSampleRate, kBlockSize);
        std::atomic<int> compiled { 0 };
        const auto cb = [&](const FaustEngine::ParamList&, const std::string&) { ++compiled; };
        const auto waitFor = [](auto&& done)
        {
            for (int ms = 0; ms < 15000 && ! done(); ++ms)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return done();
        };

        engine.compile(kPlainGain, cb);
        check(waitFor([&] { return engine.isReady(); }), "a first patch is live in the bare engine");

        const bool entered = engine.enterAudio();
        engine.compile(kMonoGain, cb);
        check(entered && waitFor([&] { return ! engine.isReady(); }), "a swap starts inside a block");

        juce::AudioBuffer<float> buffer(2, kBlockSize);
        for (int ch = 0; ch < 2; ++ch)
            juce::FloatVectorOperations::fill(buffer.getWritePointer(ch), 0.5f, kBlockSize);
        onAudioThread([&] { engine.process(buffer); });
        check(compiled.load() == 1, "the swap waits for that block");
        check(buffer.getSample(0, kBlockSize - 1) != 0.5f, "and the block still goes through the old patch");
        if (entered)
            engine.exitAudio();
        check(waitFor([&] { return compiled.load() == 2 && engine.isReady(); }), "then the new patch goes live");
    }
    std::printf("\n");
}

// Two copies of the plugin in one project, as in any DAW session.
void checkTwoCopies()
{
    std::printf("\nTwo copies at once\n");
    const juce::String code = "import(\"stdfaust.lib\");\nf = hslider(\"Cutoff\", 800, 20, 20000, 1);\n"
                              "process = fi.lowpass(2, f), fi.lowpass(2, f);\n";
    const auto play = [](PluginForgeProcessor& p, int blocks)
    {
        std::vector<float> heard;
        juce::AudioBuffer<float> buffer(2, 512);
        juce::MidiBuffer midi;
        unsigned seed = 1;
        for (int b = 0; b < blocks; ++b)
        {
            for (int i = 0; i < 512; ++i)
                for (int ch = 0; ch < 2; ++ch)
                    buffer.setSample(ch, i, static_cast<float>(static_cast<int>(seed = seed * 1664525u + 1013904223u)) / 8.6e9f);
            p.processBlock(buffer, midi);
            heard.insert(heard.end(), buffer.getReadPointer(0), buffer.getReadPointer(0) + 512);
        }
        return heard;
    };
    PluginForgeProcessor alone, first, second;
    for (auto* p : { &alone, &first, &second })
    {
        p->prepareToPlay(48000.0, 512);
        check(loadAndAwait(*p, code), "a copy is ready");
    }

    // The other copy plays, turns its knob and loads patches all the while.
    std::atomic<bool> stop { false };
    std::atomic<int> loads { 0 }, failed { 0 };
    std::thread other([&]
    {
        while (! stop)
        {
            second.apvts.getParameter(ParamPool::slotId(0))->setValueNotifyingHost(static_cast<float>(loads % 10) / 10.0f);
            failed += ! loadAndAwait(second, "process = _ * hslider(\"G" + juce::String(loads) + "\", 0.5, 0, 1, 0.01), _;");
            play(second, 20);
            ++loads;
        }
    });
    // Long enough for the other to have loaded three patches meanwhile.
    std::vector<float> heard, expected;
    const auto playMore = [&play](PluginForgeProcessor& p, std::vector<float>& into)
    {
        const auto more = play(p, 20);
        into.insert(into.end(), more.begin(), more.end());
    };
    while (loads < 3)
        playMore(first, heard);
    stop = true;
    other.join();
    while (expected.size() < heard.size())
        playMore(alone, expected);
    check(*std::max_element(expected.begin(), expected.end()) > 0.01f, "a copy on its own makes a sound");
    check(heard == expected, "one copy sounds exactly as it does alone, while the other changes patch "
                                 + juce::String(loads.load()) + " times");
    check(failed == 0, "and every one of those patches loaded");
    check(first.currentSource() == code, "and keeps its own patch");
}

// A key held down while a new instrument arrives must not sound for ever.
void checkNoteHeldAcrossASwap()
{
    std::printf("\nA note held across a patch swap\n");
    const auto instrument = [](const char* wave)
    {
        return juce::String("import(\"stdfaust.lib\");\nprocess = ") + wave
             + "(hslider(\"freq\", 440, 20, 20000, 1)) * button(\"gate\") * hslider(\"gain\", 0.5, 0, 1, 0.01) <: _, _;\n";
    };
    PluginForgeProcessor p;
    p.prepareToPlay(48000.0, 512);
    const auto loudness = [&](const juce::MidiMessage* message, int blocks)
    {
        juce::AudioBuffer<float> buffer(2, 512);
        float last = 0.0f;
        for (int b = 0; b < blocks; ++b)
        {
            juce::MidiBuffer midi;
            if (b == 0 && message != nullptr) midi.addEvent(*message, 0);
            buffer.clear();
            p.processBlock(buffer, midi);
            last = buffer.getMagnitude(0, 512);
        }
        return last;
    };
    const auto on = juce::MidiMessage::noteOn(1, 60, 0.8f), off = juce::MidiMessage::noteOff(1, 60);
    check(loadAndAwait(p, instrument("os.osc")), "an instrument is ready");
    check(loudness(&on, 20) > 0.02f, "a held note sounds");
    check(loadAndAwait(p, instrument("os.sawtooth")), "another instrument takes its place");
    loudness(nullptr, 20);
    check(loudness(&off, 40) < 1.0e-4f, "once the key is up, nothing sounds");
    check(loudness(&on, 20) > 0.02f, "the next note plays");
    check(loudness(&off, 40) < 1.0e-4f, "and stops");
}

#include "ReportReplay.h"

// ── PF-075: a chord, held ────────────────────────────────────────────────────
// Someone playing a chord heard "up to 5 voices". The engine has one.
constexpr int kChord[] = { 60, 64, 67, 71, 74 };   // sines, so no note hides in another's harmonics

// Plays the chord, `apart` blocks between notes, and holds it. Returns the left channel.
std::vector<float> renderChord(PluginForgeProcessor& p, int apart, int blocks)
{
    std::vector<float> out;
    juce::AudioBuffer<float> buffer(2, kBlockSize);
    for (int b = 0; b < blocks; ++b)
    {
        juce::MidiBuffer midi;
        for (int i = 0; i < 5; ++i)
            if (b == i * apart)
                midi.addEvent(juce::MidiMessage::noteOn(1, kChord[i], (juce::uint8) 100), i);
        buffer.clear();
        onAudioThread([&] { p.processBlock(buffer, midi); });
        out.insert(out.end(), buffer.getReadPointer(0), buffer.getReadPointer(0) + kBlockSize);
    }
    return out;
}

// How loud one note is in part of a recording: the size of its sine wave.
double noteLevel(const std::vector<float>& x, int note, double fromSeconds, double seconds)
{
    const int start = (int) (fromSeconds * kSampleRate), n = (int) (seconds * kSampleRate);
    const double w = juce::MathConstants<double>::twoPi * 440.0 * std::pow(2.0, (note - 69) / 12.0) / kSampleRate;
    double re = 0, im = 0, sum = 0;
    for (int i = 0; i < n; ++i)
    {
        const double hann = 0.5 - 0.5 * std::cos(juce::MathConstants<double>::twoPi * i / n);
        re += hann * x[(size_t) (start + i)] * std::cos(w * i);
        im += hann * x[(size_t) (start + i)] * std::sin(w * i);
        sum += hann;
    }
    return 2.0 * std::sqrt(re * re + im * im) / sum;
}

void checkHeldChord()
{
    std::printf("  --- PF-075: a rolled chord, held ---\n\n");
    const juce::String voice = "import(\"stdfaust.lib\"); freq = hslider(\"freq\",440,20,8000,0.01);"
                               "gain = hslider(\"gain\",0.5,0,1,0.01); gate = button(\"gate\");"
                               "voice = os.osc(freq)*gain*en.adsr(0.01,0.1,0.8,1.5,gate);";
    constexpr int apart = 6;                                             // 64 ms between notes
    constexpr double lastOn = 4 * apart * kBlockSize / kSampleRate;
    const auto earlierNotes = [](const std::vector<float>& x, double from)
    {
        double loudest = 0.0;
        for (int i = 0; i < 4; ++i)
            loudest = std::max(loudest, noteLevel(x, kChord[i], from, 0.5));
        return loudest / noteLevel(x, kChord[4], from, 0.5);
    };
    const auto play = [&](const char* process)
    {
        PluginForgeProcessor p;
        p.setPlayConfigDetails(2, 2, kSampleRate, kBlockSize);
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, voice + process), "a voice is ready");
        return renderChord(p, apart, 400);
    };

    const auto dry = play("process = voice <: _,_;");
    check(noteLevel(dry, kChord[4], 3.5, 0.5) > 0.5, "the last note is held");
    check(earlierNotes(dry, lastOn + 0.05) < 0.001, "the four before it are gone at once, without a tail");

    const auto reverb = play("process = voice <: _, re.mono_freeverb(0.9,0.5,0.3,0) :> _ <: _,_;");
    check(earlierNotes(reverb, lastOn + 0.05) > 0.03, "a reverb keeps them ringing for a moment");
    check(earlierNotes(reverb, 3.5) < 0.001, "and then only the last one is left");
}

// ── PF-107: every note starts its envelope again ─────────────────────────────
struct Note { int on, off, key; };      // in samples

// The left channel of `notes` played through the plugin, `blockSize` samples at a time.
std::vector<float> renderNotes(PluginForgeProcessor& p, const std::vector<Note>& notes, int samples, int blockSize)
{
    std::vector<float> out;
    juce::AudioBuffer<float> buffer(2, blockSize);
    for (int start = 0; start < samples; start += blockSize)
    {
        juce::MidiBuffer midi;
        const auto in = [&](int when) { return when >= start && when < start + blockSize; };
        for (const auto& n : notes)     // in order, so a release comes before the next key at the same moment
        {
            if (in(n.on))  midi.addEvent(juce::MidiMessage::noteOn(1, n.key, (juce::uint8) 100), n.on - start);
            if (in(n.off)) midi.addEvent(juce::MidiMessage::noteOff(1, n.key), n.off - start);
        }
        buffer.clear();
        onAudioThread([&] { p.processBlock(buffer, midi); });
        out.insert(out.end(), buffer.getReadPointer(0), buffer.getReadPointer(0) + blockSize);
    }
    return out;
}

// The biggest corner in the wave: a click is one, and a sine has none.
float sharpest(const std::vector<float>& x, int from, int to)
{
    float most = 0.0f;
    for (int i = from; i < to; ++i)
        most = std::max(most, std::abs(x[(size_t) i + 1] - 2.0f * x[(size_t) i] + x[(size_t) i - 1]));
    return most;
}

void checkEveryNoteStartsAgain()
{
    std::printf("\nPF-107: every note starts again\n");
    const juce::String head = "import(\"stdfaust.lib\"); freq = hslider(\"freq\",440,20,8000,0.01);"
                              "gain = hslider(\"gain\",0.5,0,1,0.01); gate = button(\"gate\");";
    constexpr int kApart = 24000;       // half a second between notes
    const auto loudness = [](const std::vector<float>& x, int from, int length)
    {
        float peak = 0.0f;
        for (int i = from; i < from + length; ++i)
            peak = std::max(peak, std::abs(x[(size_t) i]));
        return peak;
    };

    // The mono patch and the stereo one take different ways through FaustEngine::process.
    for (const char* output : { ";", " <: _,_;" })
        for (const int block : { 1, 64, 512 })
        {
            PluginForgeProcessor p;
            p.setPlayConfigDetails(2, 2, kSampleRate, block);
            p.prepareToPlay(kSampleRate, block);
            check(loadAndAwait(p, head + "process = os.osc(freq)*gain*en.ar(0.001,0.3,gate)" + output), "a pluck is ready");
            const juce::String in = " (" + juce::String(block) + "-sample blocks, "
                                  + (juce::String(output) == ";" ? "mono)" : "stereo)");
            struct Case { const char* what; int length; };
            for (const auto& c : { Case { "keys that overlap", kApart + 4800 }, Case { "notes back to back", kApart },
                                   Case { "notes with a gap", kApart - 4800 },  Case { "notes of one sample", 1 } })
            {
                std::vector<Note> notes;
                for (int i = 0; i < 4; ++i)
                    notes.push_back({ i * kApart, i * kApart + c.length, 60 + 2 * i });
                const auto x = renderNotes(p, notes, 5 * kApart, block);
                float quietest = 1.0f;
                for (int i = 0; i < 4; ++i)
                    quietest = std::min(quietest, loudness(x, i * kApart, 4800));
                check(quietest > 0.7f, juce::String(c.what) + ": all four sound" + in);
                check(loudness(x, 5 * kApart - 512, 512) < 1.0e-3f, "and then it is quiet" + in);
            }
        }

    // Held notes, cut off at full level by the next key. Without the fade the wave drops to 0.
    for (const char* envelope : { "en.adsr(0.01,0.1,0.8,0.3,gate)", "gate" })
    {
        PluginForgeProcessor p;
        p.setPlayConfigDetails(2, 2, kSampleRate, kBlockSize);
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, head + "process = os.osc(freq)*gain*" + envelope + " <: _,_;"), "a held voice is ready");
        std::vector<Note> notes;
        for (int i = 0; i < 40; ++i)    // every phase of the wave gets its turn
            notes.push_back({ i * 5120, i * 5120 + 5400, 57 + i % 5 });
        const auto x = renderNotes(p, notes, 41 * 5120, kBlockSize);
        const float worst = sharpest(x, 1000, 39 * 5120 + 4000);
        // The wave's own steepest step is 0.03 here. A note cut off at full level is 0.6.
        check(worst < 0.05f, juce::String("no click where one held note takes over from another, with ")
                                 + envelope + " (" + juce::String(worst, 4) + ")");
        check(loudness(x, 20 * 5120 + 2000, 2000) > 0.5f, "and it goes on sounding");
    }

    // These move a long way in one sample by themselves. The fade must take that for what it is:
    // added back, it was a thump that pushed them to the output guard's ceiling, 0.97. How loud
    // each wave is by itself depends on the Faust version, so play the same notes with a gap of a
    // block before each, where nothing is restarted and nothing fades.
    // SUBTLE: `used` keeps all three voice controls in the patch without being heard. A test
    // that is always true, like (freq > 0), doesn't: Faust 2.95 sees that and drops the control.
    const juce::String used = " + (freq + gain + gate) * 1.0e-9 <: _,_;";
    struct Rough { const char* wave; int lowest; };
    for (const auto& c : { Rough { "no.noise*0.8*gate", 96 }, Rough { "os.osc(freq)*0.8", 96 },
                           Rough { "os.osc(freq)*0.8*(gate : si.smooth(0.999))", 96 },
                           Rough { "os.square(freq)*0.5", 45 }, Rough { "os.square(freq)*0.5", 83 },
                           Rough { "os.pulsetrain(freq,0.3)*0.5", 69 },
                           Rough { "os.lf_squarewave(freq)*0.5", 69 }, Rough { "os.lf_saw(freq)*0.6", 83 } })
    {
        const auto peakWith = [&](int length)
        {
            PluginForgeProcessor p;
            p.setPlayConfigDetails(2, 2, kSampleRate, kBlockSize);
            p.prepareToPlay(kSampleRate, kBlockSize);
            check(loadAndAwait(p, head + "process = " + c.wave + used), "a patch with no envelope is ready");
            std::vector<Note> notes;
            for (int i = 0; i < 40; ++i)
                notes.push_back({ i * 5120, i * 5120 + length, c.lowest + i % 7 });
            return loudness(renderNotes(p, notes, 40 * 5120, kBlockSize), 0, 40 * 5120);
        };
        const float itself = peakWith(5120 - kBlockSize), peak = peakWith(5120 + kBlockSize);
        check(itself > 0.4f && itself < 0.96f && peak < 1.03f * itself,
              juce::String("no thump where notes follow each other in ") + c.wave + " from key " + juce::String(c.lowest)
                  + " (peak " + juce::String(peak, 3) + ", by itself " + juce::String(itself, 3) + ")");
    }

    // Noise that an envelope cuts off is not a click either: noise has no wave to break.
    {
        PluginForgeProcessor p;
        p.setPlayConfigDetails(2, 2, kSampleRate, kBlockSize);
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, head + "process = no.noise*0.8*en.adsr(0.05,0.1,1,0.3,gate)" + used), "a noise voice is ready");
        std::vector<Note> notes;
        for (int i = 0; i < 40; ++i)
            notes.push_back({ i * 5120, 1 << 20, 60 });
        const auto x = renderNotes(p, notes, 40 * 5120, kBlockSize);
        float worst = 0.0f;
        for (int i = 1; i < 40; ++i)
        {
            float sum = 0.0f;
            for (int k = 0; k < 48; ++k)
                sum += x[(size_t) (i * 5120 + k)];
            worst = std::max(worst, std::abs(sum / 48.0f));
        }
        check(worst < 0.1f, "no thump where an envelope cuts noise off (" + juce::String(worst, 3) + ")");
    }

    // The host stops while a note is held. The next one starts from silence, not from there.
    {
        PluginForgeProcessor p;
        p.setPlayConfigDetails(2, 2, kSampleRate, kBlockSize);
        p.prepareToPlay(kSampleRate, kBlockSize);
        check(loadAndAwait(p, head + "process = os.osc(freq)*gain*en.adsr(0.05,0.1,0.8,0.3,gate) <: _,_;"), "a voice is ready");
        renderNotes(p, { { 0, 1 << 20, 57 } }, 20 * kBlockSize + 0, kBlockSize);
        p.prepareToPlay(kSampleRate, kBlockSize);
        const auto x = renderNotes(p, { { 0, 1 << 20, 57 } }, 2 * kBlockSize, kBlockSize);
        check(std::abs(x[0]) < 1.0e-3f && sharpest(x, 1, 500) < 0.02f, "after a stop, a note starts from silence");
    }
}

namespace
{
// A report is only worth its name if the replay finds the same problem, and finds none in
// a healthy patch. Each report goes through its text, as the user's file does.
void checkReportReplay()
{
    std::printf("\nA problem report plays back\n");
    const auto report = [](const juce::String& code, std::map<int, float> knobs = {}, const juce::String& failed = {})
    {
        PluginForgeProcessor p;
        p.setRateAndBufferSizeDetails(44100.0, 256);   // as every host does first
        p.prepareToPlay(44100.0, 256);
        if (! loadAndAwait(p, code))
            check(false, "the patch for the report compiled");
        for (const auto& [slot, value] : knobs)
            p.apvts.getParameter(ParamPool::slotId(slot))->setValueNotifyingHost(value);
        p.setPromptHistory({ "an older request" });
        if (failed.isNotEmpty())
            loadAndAwait(p, failed);
        return juce::JSON::parse(juce::JSON::toString(ProblemReport::collect(p, "it \"broke\"\nbadly", {})));
    };
    const auto said = [](const ReportReplay::Result& r) { return r.problems.joinIntoString(" | "); };

    // Quotes, a backslash, a tab, an accent, an empty line and a trailing newline.
    const auto healthyCode = juce::String::fromUTF8(
        "// \"caf\xc3\xa9\" \\ \t <&>\n\nlevel = hslider(\"Level[unit:dB]\", 0, -60, 0, 0.1) : ba.db2linear;\n"
        "import(\"stdfaust.lib\");\nprocess = _ * level, _ * level;\n");
    const auto healthy = report(healthyCode, { { 0, 0.75f } });
    check(ProblemReport::fromLines(healthy["code"]) == healthyCode, "the code comes back exactly");
    check(ProblemReport::fromLines(healthy["what_happened"]) == "it \"broke\"\nbadly", "so do the user's words");
    check(static_cast<double>(healthy["audio"]["sample_rate"]) == 44100.0, "the sample rate is in it");
    check(healthy["app"]["version"].toString().isNotEmpty() && healthy["app"]["faust"].toString().isNotEmpty(),
          "it names the app's version and Faust's: " + healthy["app"]["version"].toString() + ", " + healthy["app"]["faust"].toString());
    check(healthy["recent"].toString().isNotEmpty() || healthy["recent"].size() > 0, "it says what happened lately");
    check(! juce::JSON::toString(healthy).contains("an older request"), "earlier requests stay out of it");
    {
        PluginForgeProcessor p;
        p.prepareToPlay(44100.0, 256);
        const auto state = ProblemReport::projectState(healthy);
        juce::String error;
        check(ReportReplay::awaitLoad(p, [&] { p.setStateInformation(state.getData(), (int) state.getSize()); }, error),
              "its project opens");
        check(std::abs(p.apvts.getParameter(ParamPool::slotId(0))->getValue() - 0.75f) < 1.0e-4f, "with the knob where it was");
    }
    const auto quiet = ReportReplay::replay(healthy);
    check(quiet.problems.isEmpty(), "a healthy patch has no problems: " + said(quiet));

    // 1/x is only broken with the knob at 0.
    const juce::String divides = "process = _ / hslider(\"Size\", 1, 0, 1, 0.01), _;";
    const auto atEnd = ReportReplay::replay(report(divides));
    check(atEnd.problems.size() == 1 && said(atEnd).startsWith("\"Size\" at its lowest: the sound was muted"),
          "a patch that breaks at one end of a knob is caught there, and only there: " + said(atEnd));
    const auto asItWas = ReportReplay::replay(report(divides, { { 0, 0.0f } }));
    check(said(asItWas).contains("as it was: the sound was muted"), "with the knob saved there, it is caught at once: " + said(asItWas));

    const auto refused = ReportReplay::replay(report(healthyCode, {}, "process = nonsense;"));
    check(refused.problems.size() == 1 && said(refused).contains("still doesn't compile"), "so is a patch that doesn't compile: " + said(refused));
    {
        PluginForgeProcessor p;
        p.prepareToPlay(44100.0, 256);
        loadAndAwait(p, "process = nonsense;");
        check(p.lastFailedSource().isNotEmpty() && loadAndAwait(p, healthyCode) && p.lastFailedSource().isEmpty(),
              "a failed patch is forgotten once another plays");
    }
    check(said(ReportReplay::replay(report("process = _ * 0, _ * 0;"))).contains("as it was: silent"), "and one that is silent");
    check(ReportReplay::replay(juce::JSON::parse("{}")).problems.size() == 1, "another file is refused");

    // What it hears must not depend on the size of the report's blocks.
    for (const int block : { 16, 512 })
    {
        const auto with = [&](const juce::String& code)
        {
            const auto r = report(code);
            r["audio"].getDynamicObject()->setProperty("block_size", block);
            return ReportReplay::replay(r);
        };
        const auto at = ", in blocks of " + juce::String(block);
        const auto slow = with("process = (+ ~ *(1.02)), _;");
        check(said(slow).contains("as it was: the sound was muted"), "a slow runaway is caught" + at + ": " + said(slow));
        const auto late = with("process = @(35280), @(35280);");
        check(late.problems.isEmpty(), "a delay of 0.8 s isn't silence" + at + ": " + said(late));
    }

    const auto newer = report(healthyCode);
    newer.getDynamicObject()->setProperty("project", ProblemReport::toLines("<PluginForgeState schemaVersion=\"99\"/>"));
    check(said(ReportReplay::replay(newer)) == "the project was saved by a newer version of the plugin",
          "a project from a newer version is named as one");

    const auto home = juce::File::getSpecialLocation(juce::File::userHomeDirectory).getFullPathName();
    const auto cleaned = ProblemReport::withoutPrivateParts(home + "/x: bad key gsk_abcdefghijklmnopqrstuv, task-one, AIzaSyA1234567890123456789012");
    check(cleaned == "~/x: bad key [key removed], task-one, [key removed]", "an error loses the home folder and keys: " + cleaned);

    EventLog log;
    for (int i = 0; i < 3; ++i) log.add("saved");
    for (int i = 0; i < 60; ++i) log.add("load " + juce::String(i));
    log.add("saved"); log.add("saved");
    const auto lines = log.lines();
    check(lines.size() == (int) EventLog::kKept && lines[lines.size() - 1].endsWith("saved (2 times)"),
          "the log keeps the last 50 events and counts repeats: " + lines[lines.size() - 1]);
}
}

int main(int argc, char** argv)
{
    if (argc == 3 && juce::String(argv[1]) == "--replay")
    {
        juce::ScopedJuceInitialiser_GUI juceInit;
        return ReportReplay::run(juce::File(juce::String::fromUTF8(argv[2])));
    }
    if (argc >= 4 && juce::String(argv[1]) == "--capture")
    {
        int note = kCaptureNote;
        if (argc == 6 && juce::String(argv[4]) == "--note")
            note = juce::String::fromUTF8(argv[5]).getIntValue();
        else if (argc != 4)
        {
            std::printf("usage: OfflineRenderTest [--capture <in.dsp> <out.wav> [--note <n>]]\n");
            return 2;
        }
        juce::ScopedJuceInitialiser_GUI juceInit;
        return runCapture(juce::String::fromUTF8(argv[2]),
                          juce::String::fromUTF8(argv[3]), note);
    }
#if PF_RTSAN_BUILD
    if (argc == 3 && juce::String(argv[1]) == "--canary")
        return runCanary(argv[2]);
#endif
    if (argc > 1)
    {
        std::printf("usage: OfflineRenderTest [--capture <in.dsp> <out.wav> [--note <n>]]\n");
        return 2;
    }

    // SUBTLE: this must outlive every PluginForgeProcessor below. The APVTS ctor calls
    // startTimerHz(10) (juce_AudioProcessorValueTreeState.cpp:265 -> juce_Timer.cpp:352),
    // and Timer::startTimer asserts a MessageManager exists (juce_Timer.cpp:336). Without
    // this line the assertion fires once per processor and the run leaks TimerThread,
    // AsyncUpdater, Thread and 3x WaitableEvent at exit.
    //
    // It was cosmetic until adab1fc added a gdb post-mortem to the CI step. jassertfalse
    // breaks ONLY under a debugger (juce_PlatformDefs.h -- `if (juce_isRunningUnderDebugger())
    // JUCE_BREAK_IN_DEBUGGER`), so the bare run printed the assertion and continued, while
    // the gdb re-run trapped on the FIRST one and never reached the real fault. That is why
    // four red CI runs were read as a Timer bug: the post-mortem meant to make the SIGILL
    // "describe itself" was describing something else entirely. See PF-026/PF-027.
    juce::ScopedJuceInitialiser_GUI juceInit;

    std::printf("OfflineRenderTest — objective half of the P6 battery\n");
    std::printf("  built as: %s (PF_IS_SYNTH=%d)\n",
                PF_IS_SYNTH ? "INSTRUMENT" : "effect", (int) PF_IS_SYNTH);
    std::printf("  %d well-behaved patches, %d pathological controls, %d arity cases\n",
                (int) kWellBehaved.size(), (int) kPathological.size(), (int) kArity.size());
    std::printf("  %.0f Hz, %d-sample blocks, %d blocks (~%.1fs) per patch\n\n",
                kSampleRate, kBlockSize, kBlocks,
                kBlocks * kBlockSize / kSampleRate);

#if PF_RTSAN_BUILD
    checkCanaries();
#endif
    checkAudioThreadPaths();
    checkReportReplay();
    checkRemainderByZero();
    checkTwoCopies();
    checkNoteHeldAcrossASwap();
    checkHeldChord();
    checkEveryNoteStartsAgain();

    // ── Build-time plugin traits ─────────────────────────────────────────────
    // The ONLY assertions that differ between OfflineRenderTest (PF_IS_SYNTH=0)
    // and OfflineSynthRenderTest (PF_IS_SYNTH=1), and the reason the second
    // target exists at all. Before it, every harness compiled as an effect and
    // the instrument build's traits were asserted by nothing -- PluginForgeSynth
    // shipped with acceptsMidi(), its bus layout and its release tail untested.
    //
    // Asserted in BOTH directions rather than only under #if PF_IS_SYNTH, so the
    // two builds cannot silently swap behaviour and still pass.
    {
        std::printf("  --- build-time plugin traits ---\n\n");

        PluginForgeProcessor p;

        // An instrument MUST advertise MIDI input or no host routes notes to it.
        // An effect must NOT, or DAWs present it wrongly for no gain.
        check(p.acceptsMidi() == (PF_IS_SYNTH != 0),
              juce::String("acceptsMidi() is ") + (PF_IS_SYNTH ? "true" : "false")
                  + " for this build");

        // Reporting 0 on an instrument lets a host stop calling processBlock the
        // moment the last note ends, truncating the release.
        check((p.getTailLengthSeconds() > 0.0) == (PF_IS_SYNTH != 0),
              juce::String("getTailLengthSeconds() is ")
                  + juce::String(p.getTailLengthSeconds(), 1) + "s");

        check(! p.producesMidi(), "producesMidi() is false in both builds");

        // ── Bus layouts ──────────────────────────────────────────────────────
        // Until isBusesLayoutSupported existed, JUCE's default accepted ANY
        // layout (juce_AudioProcessor.h:1329) while FaustEngine::kMaxChannels is
        // 2 -- so a 5.1 host was told yes and then got its dry input back.
        using CS = juce::AudioChannelSet;
        auto layout = [](const CS& in, const CS& out)
        {
            PluginForgeProcessor::BusesLayout l;
            l.inputBuses.add(in);
            l.outputBuses.add(out);
            return l;
        };

        check(p.checkBusesLayoutSupported(layout(CS::stereo(), CS::stereo())),
              "stereo in / stereo out is accepted");

        // The instrument case: nothing to process. Accepting this is what lets a
        // DAW instantiate the plugin on an instrument track at all.
        check(p.checkBusesLayoutSupported(layout(CS::disabled(), CS::stereo()))
                  == (PF_IS_SYNTH != 0),
              juce::String("a DISABLED input bus is ")
                  + (PF_IS_SYNTH ? "accepted (instrument)" : "refused (effect)"));

        // Beyond what scratch is sized for. Refused rather than silently ignored.
        check(! p.checkBusesLayoutSupported(layout(CS::stereo(), CS::create5point1())),
              "5.1 output is REFUSED, not silently passed through");
        check(! p.checkBusesLayoutSupported(layout(CS::create5point1(), CS::stereo())),
              "5.1 input is REFUSED");

        std::printf("\n");
    }

    // ── PF-062: pre-generation output must not be dirty-memory garbage ──────
    // Before ANY patch is loaded, faustEngine.enterAudio() returns false
    // (ready == false) and processBlock takes its early-return path
    // (PluginProcessor.cpp:251). An effect's buffer holds the host's real
    // input there, so leaving it untouched is a legitimate passthrough. An
    // instrument has no input bus -- nothing to "pass through" -- so the
    // buffer instead held whatever memory the host/JUCE last left in it.
    // pluginval caught this as literal NaN/subnormal output from a
    // freshly-loaded, never-generated PluginForge Synth (found 2026-08-16,
    // ~44% of its Audio-processing sub-tests failing). Poisoning the buffer
    // with NaN here reproduces that dirty-memory scenario deterministically.
    {
        std::printf("  --- pre-generation output (PF-062) ---\n\n");

        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);

        const int outChans = std::max(p.getTotalNumOutputChannels(), 1);
        juce::AudioBuffer<float> buffer(outChans, kBlockSize);
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            for (int i = 0; i < buffer.getNumSamples(); ++i)
                buffer.setSample(ch, i, std::numeric_limits<float>::quiet_NaN());

        juce::MidiBuffer midi;
        onAudioThread([&] { p.processBlock(buffer, midi); });

        Stats s;
        double sumSq = 0.0, sum = 0.0;
        accumulate(s, buffer, sumSq, sum);

        if (PF_IS_SYNTH)
            check(! s.anyNaN && ! s.anyInf,
                  "instrument with no patch yet clears a dirty buffer instead of echoing it");
        else
            check(s.anyNaN,
                  "effect with no patch yet still passes its (poisoned) input through untouched");

        std::printf("\n");
    }

    // ── Well-behaved corpus ──────────────────────────────────────────────────
    for (const auto& patch : kWellBehaved)
    {
        std::printf("  %s  (%s)\n", patch.name, patch.category);

        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);

        int mappedParams = 0;
        p.onFaustCompileSuccess = nullptr;

        if (! loadAndAwait(p, patch.source))
        {
            check(false, juce::String(patch.name) + ": JIT compile succeeded");
            continue;
        }
        check(true, "JIT compiled and a DSP went live");

        const auto s = render(p, kSampleRate, kBlockSize, kBlocks);

        check(! s.anyNaN, "no NaN in rendered output");
        check(! s.anyInf, "no Inf in rendered output");
        check(s.sampleCount > 0, "output samples were produced");

        // Not silent. The test signal is ~0.28 RMS in; a patch that outputs
        // nothing at all is broken even if it compiled.
        check(s.rms > 1.0e-4f,
              juce::String("output is not silent (rms ") + juce::String(s.rms, 5) + ")");

        // Bounded. OutputGuard soft-limits, so this also confirms the guard did
        // not have to rescue a patch that should never have needed rescuing.
        check(s.peak <= 4.0f,
              juce::String("peak is bounded (") + juce::String(s.peak, 3) + ")");
        check(s.rms < 2.0f,
              juce::String("rms is not exploding (") + juce::String(s.rms, 5) + ")");

        // No DC runaway. A little DC is legitimate for some topologies; a large
        // constant offset is a defect and eats headroom.
        check(std::abs(s.dc) < 0.1f,
              juce::String("no DC runaway (mean ") + juce::String(s.dc, 5) + ")");

        // A well-behaved patch must not have tripped the safety net.
        check(! p.isOutputMuted(), "OutputGuard did NOT need to mute this patch");

        // Parameter mapping: what the patch declares is what the pool published.
        if (patch.expectedParams >= 0)
        {
            // Read the slot->label map directly. This used to serialise a blob and
            // count <SlotLabels> children, but that node was dropped from the
            // persisted format on 2026-07-27 (nothing read it) — so the mapping is
            // now observed where it actually lives, in the processor.
            mappedParams = p.currentLabelsForTest().size();
            check(mappedParams == patch.expectedParams,
                  juce::String("parameter count matches the patch (expected ")
                      + juce::String(patch.expectedParams) + ", mapped "
                      + juce::String(mappedParams) + ")");
        }
        std::printf("\n");
    }

    // ── Pathological controls — the assertions must be able to fail ──────────
    std::printf("  --- negative controls: OutputGuard must catch these ---\n\n");
    for (const auto& patch : kPathological)
    {
        std::printf("  %s  (%s)\n", patch.name, patch.category);

        PluginForgeProcessor p;
        p.prepareToPlay(kSampleRate, kBlockSize);

        if (! loadAndAwait(p, patch.source))
        {
            // A pathological patch that does not even compile tells us nothing
            // about OutputGuard. Report and move on rather than failing: the
            // Faust compiler rejecting it is a legitimate outcome.
            std::printf("    [SKIP] did not compile — nothing for the guard to catch\n\n");
            continue;
        }

        const auto s = render(p, kSampleRate, kBlockSize, kBlocks);

        // Whatever the patch did internally, what reaches the output must be safe.
        check(! s.anyNaN, "no NaN reaches the output (guard caught it)");
        check(! s.anyInf, "no Inf reaches the output (guard caught it)");
        check(s.peak <= 4.0f,
              juce::String("output stays bounded (peak ") + juce::String(s.peak, 3) + ")");
        check(std::abs(s.dc) < 0.5f,
              juce::String("DC is blocked or muted (mean ")
                  + juce::String(s.dc, 5) + ")");

        // The assertion that makes the four above mean something. Without it, a
        // patch that produced pure silence would satisfy every safety check
        // while proving nothing about OutputGuard.
        if (patch.expectedTrip != OutputGuard::Trip::None)
        {
            check(p.isOutputMuted(),
                  "OutputGuard actually TRIPPED (not merely a quiet patch)");
            check(p.outputTrip() == patch.expectedTrip,
                  juce::String("tripped as ") + tripName(patch.expectedTrip)
                      + " (got " + tripName(p.outputTrip()) + ")");
        }
        else
        {
            // DC offset is handled by the DC blocker, which is continuous
            // filtering rather than a latched trip -- so the guard must NOT mute.
            check(! p.isOutputMuted(),
                  "handled without muting (DC blocker, not a latched trip)");
        }
        std::printf("\n");
    }

    // ── Silent-at-default: a real hazard the objective half cannot resolve ───
    {
        std::printf("  --- silent at declared defaults (a limitation, pinned) ---\n\n");
        for (const auto& patch : kSilentByDefault)
        {
            std::printf("  %s  (%s)\n", patch.name, patch.category);

            PluginForgeProcessor p;
            p.prepareToPlay(kSampleRate, kBlockSize);
            if (! loadAndAwait(p, patch.source))
            {
                check(false, juce::String(patch.name) + ": compiled");
                continue;
            }

            const auto s = render(p, kSampleRate, kBlockSize, kBlocks);

            // Asserted SILENT, deliberately. If this ever starts producing audio,
            // either LoadMode::Fresh stopped honouring declared defaults or the
            // patch changed — both worth knowing.
            check(s.rms < 1.0e-4f,
                  juce::String("renders SILENT at its declared defaults, as designed "
                               "(rms ") + juce::String(s.rms, 7) + ")");
            check(! s.anyNaN && ! s.anyInf, "silence is clean, not NaN");
            std::printf("      NOTE: to a user who just clicked Generate this is\n"
                        "      indistinguishable from a dead patch. The objective\n"
                        "      battery cannot tell them apart — silence is correct here.\n");
            std::printf("\n");
        }
    }

    // ── Arity: the host is stereo, and the patch may not be ──────────────────
    {
        std::printf("  --- arity: the patch's channel count vs the host's ---\n\n");
        for (const auto& patch : kArity)
        {
            std::printf("  %s  (%s)\n", patch.name, patch.category);

            PluginForgeProcessor p;
            p.prepareToPlay(kSampleRate, kBlockSize);

            const bool compiled = loadAndAwait(p, patch.source);

            if (! patch.mustCompile)
            {
                // The assertion is on the REJECTION, and the patch is deliberately
                // not rendered even when it slips through: a patch with more
                // channels than the host dereferences JUCE's null terminator on
                // the audio thread, and a test binary that segfaults reports
                // nothing about the eleven checks after it. A readable FAIL is
                // worth more here than a demonstration.
                check(! compiled,
                      "REJECTED at compile, before it could reach the audio thread");
                if (compiled)
                    std::printf("      NOTE: this patch is LIVE with an arity the host\n"
                                "      cannot serve. Not rendered on purpose — see above.\n");
                std::printf("\n");
                continue;
            }

            if (! compiled)
            {
                check(false, juce::String(patch.name) + ": JIT compile succeeded");
                std::printf("\n");
                continue;
            }
            check(true, "JIT compiled and a DSP went live");

            const auto cs = renderPerChannel(p, kSampleRate, kBlockSize, kBlocks);

            check(cs.rms[0] > 1.0e-4f,
                  juce::String("left channel carries signal (rms ")
                      + juce::String(cs.rms[0], 5) + ")");
            check(cs.rms[1] > 1.0e-4f,
                  juce::String("right channel carries signal (rms ")
                      + juce::String(cs.rms[1], 5) + ")");

            if (patch.mustBeMono)
            {
                // The load-bearing one. Both channels being non-silent is NOT
                // evidence the mono output was duplicated — before the arity fix
                // channel 1 held the untouched dry input, which is non-silent and
                // wrong. Only sample-identity distinguishes the two.
                // NOTE: juce::String(const char*) asserts the literal is ASCII
                // (juce_String.cpp:315, CharPointer_ASCII::isValidString) -- an
                // em dash here fires a JUCE assertion mid-run. Punctuation in
                // check() messages stays ASCII; std::printf is unaffected.
                check(cs.maxAbsDiff < 1.0e-6f,
                      juce::String("both channels are IDENTICAL - the mono output was "
                                   "duplicated, not left holding dry input (max |L-R| ")
                          + juce::String(cs.maxAbsDiff, 7) + ")");
            }
            else
            {
                // A 1-in/2-out patch splitting into a lowpass and a highpass must
                // NOT come out identical; if it does, one branch overwrote the
                // other through the aliased input pointer.
                check(cs.maxAbsDiff > 1.0e-4f,
                      juce::String("the two outputs are genuinely different - no "
                                   "aliasing collapse (max |L-R| ")
                          + juce::String(cs.maxAbsDiff, 5) + ")");
            }

            check(! p.isOutputMuted(), "OutputGuard did NOT need to mute this patch");
            std::printf("\n");
        }
    }

    // ── Instruments: MIDI must reach the DSP ─────────────────────────────────
    {
        std::printf("  --- instruments: the voice contract and MIDI ---\n\n");
        for (const auto& patch : kInstruments)
        {
            std::printf("  %s  (%s)\n", patch.name, patch.category);

            PluginForgeProcessor p;
            p.prepareToPlay(kSampleRate, kBlockSize);

            if (! loadAndAwait(p, patch.source))
            {
                check(false, juce::String(patch.name) + ": JIT compile succeeded");
                std::printf("\n");
                continue;
            }
            check(true, "JIT compiled and a DSP went live");

            // isInstrumentForTest() is the predicate --capture uses to decide
            // whether to play a note, since --capture loads an arbitrary file
            // and cannot hardcode the answer the way this corpus does. Checked
            // on BOTH polarities here, including "sine with a freq knob but no
            // gate" (below), which must answer false -- the direction that
            // would otherwise make every effect capture start playing notes.
            check(p.isInstrumentForTest() == patch.isInstrument,
                  juce::String("isInstrumentForTest() agrees with the corpus (")
                      + (patch.isInstrument ? "instrument" : "effect") + ")");

            // The three voice controls must not be knobs. This is the assertion
            // that keeps ParamPool from overwriting every note.
            const int knobs = p.currentLabelsForTest().size();
            check(knobs == patch.expectedParams,
                  juce::String("user knobs exclude the voice controls (expected ")
                      + juce::String(patch.expectedParams) + ", mapped "
                      + juce::String(knobs) + ")");

            if (! patch.isInstrument)
            {
                // Not an instrument: it should drone with no MIDI at all, and
                // keep every knob it declared.
                const auto s = render(p, kSampleRate, kBlockSize, 40);
                check(s.rms > 1.0e-4f,
                      juce::String("sounds WITHOUT any MIDI, as an effect should (rms ")
                          + juce::String(s.rms, 5) + ")");

                // ── The keyboard queue must still DRAIN for a non-instrument ──
                // W3.2, and this assertion exists because the first version of
                // that code got it wrong: the drain was written inside the
                // isInstrument() gate, so an effect patch never emptied the ring.
                // It would fill to capacity, every further keypress would count
                // as dropped, and the next instrument the user generated would
                // receive the whole stale backlog as one burst.
                //
                // Push more than the ring holds (256) and assert nothing was
                // dropped -- which is only true if processBlock is emptying it.
                // RED CASE, measured: with the drain back inside the gate,
                // droppedKeyboardNotes() reaches 545 here and this fails.
                for (int i = 0; i < 400; ++i)
                {
                    p.pushKeyboardNote(60, 100, true);
                    p.pushKeyboardNote(60, 0, false);
                    if ((i % 8) == 0)
                        (void) render(p, kSampleRate, kBlockSize, 1);
                }
                (void) render(p, kSampleRate, kBlockSize, 2);

                check(p.droppedKeyboardNotes() == 0,
                      juce::String("the note queue DRAINS even for an effect (dropped ")
                          + juce::String((int) p.droppedKeyboardNotes()) + ")");

                const auto afterKeys = render(p, kSampleRate, kBlockSize, 20);
                check(afterKeys.rms > 1.0e-4f,
                      "an effect keeps sounding and is unmoved by keyboard notes");

                std::printf("\n");
                continue;
            }

            // Silent until played. 40 blocks (~0.43 s) of no MIDI at all.
            const auto quiet = render(p, kSampleRate, kBlockSize, 40);
            check(quiet.rms < 1.0e-4f,
                  juce::String("SILENT with no note held (rms ")
                      + juce::String(quiet.rms, 7) + ")");

            // Now play one. Held for 40 blocks, then released, 80 blocks total.
            //
            // 80 rather than 60 so the tail window sits COMFORTABLY past the
            // release rather than straddling its end: blocks 76-79 are
            // 0.384-0.427 s after note-off, against the corpus's longest release
            // of 0.2 s. See kTailBlocks for what the old 60/last-one window did.
            const auto mr = renderWithMidi(p, kSampleRate, kBlockSize, 80, 40, 69, 100);

            check(mr.held.rms[0] > 1.0e-3f,
                  juce::String("SOUNDS while a note is held (rms ")
                      + juce::String(mr.held.rms[0], 5) + ")");
            check(mr.held.rms[1] > 1.0e-3f,
                  juce::String("reaches both channels (right rms ")
                      + juce::String(mr.held.rms[1], 5) + ")");

            // Release. The envelope must actually let go -- this is the
            // gate-driven sibling of the render oracle's never_decays gate, and
            // it is what would catch an ADSR whose release is mis-scaled
            // (PF-045: seconds vs samples turns a 200 ms release into 2.7 hours).
            // 1% of held, not 10%. A correct window affords a much tighter
            // threshold than the straddling one did, and tighter is what makes
            // this catch a mis-scaled release (PF-045: seconds read as samples
            // turns a 200 ms release into 2.7 hours) rather than merely notice a
            // patch that stopped entirely.
            check(mr.tailRms < mr.held.rms[0] * 0.01f,
                  juce::String("DECAYS after note-off (tail rms ")
                      + juce::String(mr.tailRms, 7) + " vs held "
                      + juce::String(mr.held.rms[0], 5) + ")");

            check(! p.isOutputMuted(), "OutputGuard did NOT need to mute this patch");

            // ── The same note, from the on-screen keyboard ────────────────────
            // W3.2. The keyboard cannot write a DSP zone itself (its callbacks
            // are on the message thread), so it queues into NoteRing and
            // processBlock drains it. This asserts the drain exists and lands on
            // the same voice the MidiBuffer walk does.
            //
            // RED CASE, measured: with the `while (noteRing.pop(ev))` loop
            // deleted from processBlock, the "SOUNDS" and "SAME note" checks
            // below fail on EVERY instrument in the corpus at held rms 0.00000
            // against a MIDI rms of 0.39689-0.77979. Nothing ever reaches the
            // voice.
            //
            // ⚠️ Note which check carries the weight. The release assertion below
            // still reported OK in that run, because a tail of ~0 is trivially
            // under 1% of a held level of ~0 -- it is the "SOUNDS" check that has
            // teeth, and the release check is only meaningful ON TOP of it. This
            // is the en.ar shape from 2026-08-01 (an assertion that passed
            // whether or not the thing it named worked), recorded here so the
            // next reader does not mistake a green release line for evidence
            // that a note was ever produced.
            const auto kb = renderWithMidi(p, kSampleRate, kBlockSize, 80, 40, 69, 100,
                                           NoteSource::Keyboard);

            check(kb.held.rms[0] > 1.0e-3f,
                  juce::String("SOUNDS from the on-screen keyboard (rms ")
                      + juce::String(kb.held.rms[0], 5) + ")");
            check(kb.tailRms < kb.held.rms[0] * 0.01f,
                  juce::String("keyboard note-off RELEASES (tail rms ")
                      + juce::String(kb.tailRms, 7) + ")");
            check(p.droppedKeyboardNotes() == 0,
                  "no keyboard note was dropped (the ring never overflowed)");

            // The two sources must agree. A keyboard note at the same pitch and
            // velocity is the same note: if these diverge, one path is writing a
            // different zone, a different unit, or a stale velocity -- and the
            // MIDI-only assertions above would never notice.
            check(std::abs(kb.held.rms[0] - mr.held.rms[0]) < mr.held.rms[0] * 0.05f,
                  juce::String("keyboard and MIDI produce the SAME note (kb ")
                      + juce::String(kb.held.rms[0], 5) + " vs midi "
                      + juce::String(mr.held.rms[0], 5) + ")");

            // ── The hanging note ─────────────────────────────────────────────
            // Hold a note and NEVER release it (noteOnBlocks past the end, so
            // renderWithMidi emits no note-off), then do what a host does on
            // transport stop: call reset().
            //
            // RED CASE: before FaustEngine::silenceVoice() existed, reset() was
            // not overridden at all. The gate zone kept its 1, only a MIDI
            // note-off could clear it, and there were no events left to send --
            // so the patch droned forever. This assertion is the whole reason
            // the override exists.
            (void) renderWithMidi(p, kSampleRate, kBlockSize, 20, 9999, 69, 100);
            p.reset();

            // Let the release finish before measuring: 40 blocks is 0.43 s at
            // 48k, comfortably past the corpus patches' longest release (0.2 s).
            // Measuring ACROSS the release would fail a working fix.
            (void) render(p, kSampleRate, kBlockSize, 40);

            const auto afterReset = render(p, kSampleRate, kBlockSize, 20);
            check(afterReset.rms < 1.0e-4f,
                  juce::String("reset() RELEASES a held note (rms ")
                      + juce::String(afterReset.rms, 7) + ")");

            std::printf("\n");
        }
    }

    // ── PF-018: a live DSP must follow a sample-rate change ──────────────────
    // The assertion the audit asked for as an executable spec. Before the fix,
    // prepare() stored the new rate and returned, so the DSP kept running at the
    // rate it was instanceInit'd with — a 500 ms delay silently became 250 ms.
    {
    // ── Meters are captured, and take no slot ────────────────────────────────
    // Faust's hbargraph/vbargraph is an OUTPUT: the DSP writes it, the UI reads
    // it. ParamCapture's two bargraph callbacks were empty function bodies until
    // 2026-08-02, so a patch publishing a meter published nothing -- the widget
    // never entered ParamList and no metering could exist anywhere in the product.
    //
    // Two claims, and they pull in opposite directions, which is why one patch
    // asserts both: the meter must be SEEN (it reaches the published params) and
    // must NOT be given a macro slot (writing its zone would overwrite the
    // measurement with a knob position every block, and eight meters must not cost
    // eight of the 64 knobs).
    //
    // The source is the same fixture the UI gallery uses, read from disk rather
    // than duplicated here, so the two cannot drift.
    {
        std::printf("  --- meters: captured as outputs, and unslotted ---\n\n");

        const auto fixture = juce::File(__FILE__).getParentDirectory()
                                 .getChildFile("ui_fixtures")
                                 .getChildFile("06_effect_metered.dsp");
        check(fixture.existsAsFile(), "the metered fixture is on disk");

        if (fixture.existsAsFile())
        {
            PluginForgeProcessor p;
            p.prepareToPlay(kSampleRate, kBlockSize);

            if (loadAndAwait(p, fixture.loadFileAsString()))
            {
                check(true, "the metered patch JIT compiled");

                // Drive + Level + Out. The bargraph is published like any other
                // parameter: this is the half that was silently missing.
                const auto labels = p.currentLabelsForTest();
                check(labels.contains("Out"),
                      juce::String("the hbargraph reached the published params (")
                          + labels.joinIntoString(", ") + ")");

                // ...but only the two SLIDERS get slots.
                check(p.mappedSlotCountForTest() == 2,
                      juce::String("the meter takes NO macro slot (2 knobs expected, "
                                   "mapped ")
                          + juce::String(p.mappedSlotCountForTest()) + ")");

                const auto ids = p.slotIdsForTest();
                bool meterSlotted = false;
                for (const auto& id : ids)
                    if (id == "out")
                        meterSlotted = true;
                check(! meterSlotted, "no slot is bound to the meter's identity");

                // And the patch still makes audio with the meter attached --
                // attach() must not have broken the signal path.
                const auto s = render(p, kSampleRate, kBlockSize, 40);
                check(s.rms > 1.0e-4f,
                      juce::String("the metered patch still produces audio (rms ")
                          + juce::String(s.rms, 5) + ")");
                check(! s.anyNaN && ! s.anyInf,
                      "the metered patch produces no NaN/Inf");
            }
            else
            {
                check(false, "the metered patch JIT compiled");
            }
            std::printf("\n");
        }
    }

        std::printf("  --- PF-018: sample-rate change on a live DSP ---\n\n");

        PluginForgeProcessor p;
        p.prepareToPlay(44100.0, kBlockSize);
        const bool loaded = loadAndAwait(
            p, "import(\"stdfaust.lib\");\n"
               "process = fi.lowpass(2, hslider(\"Cutoff\",1000,20,20000,1)), "
               "fi.lowpass(2, hslider(\"Cutoff\",1000,20,20000,1));");
        check(loaded, "patch compiled at 44100 Hz");

        if (loaded)
        {
            check(p.liveDspSampleRateForTest() == 44100,
                  "live DSP reports 44100 Hz after the first prepare");

            // The host switches device / project rate mid-session.
            p.prepareToPlay(96000.0, kBlockSize);

            // Falling back to the host's process is silent apart from a log line, and this
            // test is also what runs on the newest libfaust.
            check(p.compiledOutsideForTest(), "the patch was compiled in the helper program (ADR-050)");

            check(p.liveDspSampleRateForTest() == 96000,
                  "live DSP FOLLOWED the change to 96000 Hz (PF-018)");

            // And it must still render safely at the new rate.
            const auto s = render(p, 96000.0, kBlockSize, 100);
            check(! s.anyNaN && ! s.anyInf, "no NaN/Inf after the rate change");
            check(s.rms > 1.0e-4f, "still producing audio after the rate change");
            check(! p.isOutputMuted(), "rate change did not trip OutputGuard");
        }
        std::printf("\n");
    }

    std::printf("%s (%d failure%s)\n",
                failures == 0 ? "PASS" : "FAIL", failures, failures == 1 ? "" : "s");
    // One machine-readable line for tools/health_report.py. The `checks` total is
    // the point: every harness here already carried an exact `failures` int and
    // threw the denominator away, so "0 failures" was indistinguishable from
    // "ran nothing". Format is fixed and shared by all seven harnesses.
    // The harness NAME must track the build, not the source file: this same .cpp
    // is compiled three times: OfflineRenderTest, OfflineSynthRenderTest, OfflineRenderRtsanTest.
    // health_report.py keys its per-lane records on this string
    // (tools/health_report.py:99), so emitting one name from both binaries would
    // silently collapse two lanes into one -- the second overwriting the first.
    std::printf("PF_SUMMARY harness=%s checks=%d failures=%d\n",
                PF_RTSAN_BUILD ? "OfflineRenderRtsanTest"
                               : PF_IS_SYNTH ? "OfflineSynthRenderTest" : "OfflineRenderTest",
                checks, failures);
    return failures == 0 ? 0 : 1;
}
