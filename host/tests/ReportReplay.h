#pragma once
// Plays a problem report back through the real plugin and says what goes wrong.
// Included by OfflineRenderTest.cpp, for `--replay <report>` and for its own tests.
// `tools/replay_report.sh` is how to run it: that one also keeps the patch in a sandbox.
#include "../Source/ProblemReport.h"

namespace ReportReplay
{
constexpr double kSecondsPerTry = 1.5;   // a slow runaway is muted by then, and a long delay heard

struct Result
{
    juce::StringArray problems, notes;
};

// Before each step, so that a crash names the step it was in.
inline void step(const juce::String& what)
{
    std::printf("  trying: %s\n", what.toRawUTF8());
    std::fflush(stdout);
}

// Waits for a load that has been asked for already. Restoring a project starts one.
inline bool awaitLoad(PluginForgeProcessor& p, const std::function<void()>& start, juce::String& error)
{
    std::mutex m;
    std::condition_variable cv;
    bool done = false, ok = false;
    p.onFaustCompileSuccess = [&](const FaustEngine::ParamList&)
    { const std::lock_guard<std::mutex> l(m); done = ok = true; cv.notify_all(); };
    p.onFaustCompileFailure = [&](const juce::String& e, const juce::String&)
    { const std::lock_guard<std::mutex> l(m); done = true; error = e; cv.notify_all(); };
    start();
    {
        std::unique_lock<std::mutex> l(m);
        if (! cv.wait_for(l, std::chrono::seconds(30), [&] { return done; }))
            error = "The compile didn't finish in 30 seconds.";
    }
    ok = ok && awaitDspReady(p, 20000);
    p.onFaustCompileSuccess = nullptr;
    p.onFaustCompileFailure = nullptr;
    return ok;
}

struct Heard { Stats stats; bool muted = false; };

// Starts and ends with a cleared patch, so one try can't spoil the next.
inline Heard listen(PluginForgeProcessor& p, double rate, int block)
{
    p.prepareToPlay(rate, block);
    CaptureSink sink;
    const bool instrument = p.isInstrumentForTest();
    const int  blocks     = juce::roundToInt(std::ceil(kSecondsPerTry * rate / block));
    renderWithMidi(p, rate, block, blocks, instrument ? juce::jmax(1, blocks / 2) : blocks, kCaptureNote,
                   kCaptureVelocity, instrument ? NoteSource::MidiBuffer : NoteSource::None, &sink);
    if (sink.stats.sampleCount > 0)
        sink.stats.rms = static_cast<float>(std::sqrt(sink.sumSq / sink.stats.sampleCount));
    return { sink.stats, p.isOutputMuted() };
}

inline void judge(Result& r, PluginForgeProcessor& p, const Heard& h, const juce::String& when, bool silenceCounts)
{
    if (h.muted)
        r.problems.add(when + ": the sound was muted, because the patch "
                       + (p.outputTrip() == OutputGuard::Trip::NonFinite ? "produced invalid audio" : "ran away to full scale"));
    else if (h.stats.rms < 1.0e-5f)
        (silenceCounts ? r.problems : r.notes).add(when + ": silent");
}

inline Result replay(const juce::var& report)
{
    Result r;
    if (static_cast<int>(report["incant_problem_report"]) != ProblemReport::kVersion)
    {
        r.problems.add("not a problem report that this version can read");
        return r;
    }

    const auto& audio = report["audio"];
    const double rate  = juce::jlimit(8000.0, 384000.0, static_cast<double>(audio["sample_rate"]) > 0
                                                            ? static_cast<double>(audio["sample_rate"]) : 48000.0);
    const int    block = juce::jlimit(16, 8192, static_cast<int>(audio["block_size"]) > 0
                                                    ? static_cast<int>(audio["block_size"]) : 512);
    juce::String error;

    if (const auto failed = ProblemReport::fromLines(report["code_that_failed"]); failed.isNotEmpty())
    {
        step("compiling the patch that failed");
        PluginForgeProcessor p;
        p.prepareToPlay(rate, block);
        if (! awaitLoad(p, [&] { p.loadFaustCode(failed); }, error))
            r.problems.add("the patch that failed still doesn't compile: " + error.trim());
        else
            r.notes.add("the patch that failed compiles here");
    }

    if (ProblemReport::fromLines(report["code"]).isEmpty())
    {
        r.notes.add("no patch was playing");
        return r;
    }

    if (const auto xml = juce::parseXML(ProblemReport::fromLines(report["project"]));
        xml != nullptr && xml->getIntAttribute("schemaVersion") > PluginForgeProcessor::kStateSchemaVersion)
    {
        // The plugin leaves such a project alone, so waiting for a compile says nothing.
        r.problems.add("the project was saved by a newer version of the plugin");
        return r;
    }

    const auto state = ProblemReport::projectState(report);
    PluginForgeProcessor p;
    p.prepareToPlay(rate, block);
    step("opening the project");
    if (state.isEmpty()
        || ! awaitLoad(p, [&] { p.setStateInformation(state.getData(), static_cast<int>(state.getSize())); }, error))
    {
        r.problems.add("the project doesn't open: " + (error.isEmpty() ? juce::String("it can't be read") : error.trim()));
        return r;
    }

    step("playing it as it was");
    const auto asItWas = listen(p, rate, block);
    judge(r, p, asItWas, "as it was", true);

    step("stopping and starting the audio");
    p.releaseResources();
    judge(r, p, listen(p, rate, block), "after a restart", asItWas.stats.rms >= 1.0e-5f);
    for (const double other : { 44100.0, 96000.0 })
    {
        step("playing at " + juce::String(other) + " Hz");
        judge(r, p, listen(p, other, block), "at " + juce::String(other) + " Hz", false);
    }

    // One knob at a time, the others where the user had them. An on/off control has ends too.
    const auto slots = p.lastPublishedParamsForReplay();
    for (size_t i = 0; i < slots.size(); ++i)
    {
        if (slots[i].zone == nullptr || ! FaustEngine::isWritable(slots[i].kind))
            continue;
        auto* knob = p.apvts.getParameter(ParamPool::slotId(static_cast<int>(i)));
        const float was = knob->getValue();
        for (const float end : { 0.0f, 1.0f })
        {
            const auto when = "\"" + juce::String(slots[i].label) + "\" at its " + (end == 0.0f ? "lowest" : "highest");
            step(when);
            knob->setValueNotifyingHost(end);
            judge(r, p, listen(p, rate, block), when, false);
        }
        knob->setValueNotifyingHost(was);
    }

    step("saving it and opening it again");
    const auto was = p.currentSlotValues();
    juce::MemoryBlock saved;
    p.getStateInformation(saved);
    PluginForgeProcessor again;
    again.prepareToPlay(rate, block);
    if (! awaitLoad(again, [&] { again.setStateInformation(saved.getData(), static_cast<int>(saved.getSize())); }, error))
        r.problems.add("the saved project doesn't open again: " + error.trim());
    else
    {
        if (again.currentSource() != p.currentSource())
            r.problems.add("after saving and reopening, the patch is a different one");
        for (const auto& [id, value] : was)
        {
            const auto now = again.currentSlotValues();
            const auto it = now.find(id);
            if (it == now.end() || std::abs(it->second - value) > 1.0e-4f)
                r.problems.add("after saving and reopening, \"" + juce::String(id) + "\" has moved");
        }
        judge(r, again, listen(again, rate, block), "after saving and reopening", asItWas.stats.rms >= 1.0e-5f);
    }
    return r;
}

// 0: nothing went wrong. 1: something did. 2: no report there.
inline int run(const juce::File& file)
{
    const auto report = juce::JSON::parse(file.loadFileAsString());
    if (! report.isObject())
    {
        std::printf("Can't read a report from %s\n", file.getFullPathName().toRawUTF8());
        return 2;
    }
    // Marked on every line, so that no words of theirs can pass for a verdict.
    std::printf("The user wrote:\n");
    for (const auto& line : juce::StringArray::fromLines(ProblemReport::fromLines(report["what_happened"])))
        std::printf("> %s\n", line.toRawUTF8());
    const auto r = replay(report);
    for (const auto& note : r.notes)       std::printf("  note: %s\n", note.toRawUTF8());
    for (const auto& what : r.problems)    std::printf("  PROBLEM: %s\n", what.toRawUTF8());
    std::printf(r.problems.isEmpty() ? "Nothing went wrong here.\n" : "It goes wrong here: %d problem(s).\n", r.problems.size());
    return r.problems.isEmpty() ? 0 : 1;
}
}
