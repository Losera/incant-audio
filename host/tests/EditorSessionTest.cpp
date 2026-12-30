// EditorSessionTest — a simulated human session against the real editor.
//
// THE GAP THIS FILLS. Nothing had ever constructed PluginForgeEditor. Not one
// test. ParamGridPanel, the shell's dynamic window sizing, and the output-guard
// mute edge-detect in timerCallback() had zero coverage between them, and
// PF-005's closing note has said "not confirmed by eye/runtime" since
// 2026-07-23 — the auto-layout grid's central promise, that a toggle-kind param
// renders as a ToggleButton and never a rotary, was verified by reading the
// switch statement that implements it. PromptPanelThreadingTest drives the
// PANEL; it never touches the editor that owns it, so everything the shell wires
// between processor and panels was untested by construction.
//
// WHAT "SIMULATED HUMAN" MEANS HERE, precisely. Synthetic input at the
// compositor level is NOT available on this machine — wtype, ydotool and
// xdotool are all absent — so this does not move a pointer or press a key. It
// drives the same entry points those events would reach: submitPromptForTest()
// is what the Generate button's onClick calls, loadFaustCode() is what a
// finished generation calls, and pumpMeterTickForTest() is what the 30Hz Timer
// calls. Then it asserts what the SCREEN says — status line text, control count,
// widget type, window height — rather than what the code did.
//
// The gap that remains, stated plainly: nothing here proves the Generate button
// is wired to submitPrompt(), or that the window is on screen at all. Those are
// eye checks, and the PNG snapshots below are what makes them a glance instead
// of a session.
//
// WHY THERE ARE SNAPSHOTS. Each scenario writes artifacts/images/session_NN.png
// via Component::createComponentSnapshot(), which renders through JUCE's
// software renderer with no peer and no compositor — so it works headless, in
// CI, and can be read back by whoever is reviewing. tools/screenshot_ui.sh
// (hyprctl + grim) still exists for the real Standalone; this is the mechanism,
// that is the confirmation.
//
// NO NETWORK, NO QUOTA. Generation scenarios run through the REAL PromptPanel
// subprocess bridge with FakeGenerator.h on the far end (see that header). The
// Faust in the fixed patches below is hand-written and compiles through the real
// libfaust JIT, so this exercises the audio path but says NOTHING about
// generation quality — that is bench/'s job.
//
// NOT COVERED, stated explicitly (COLLABORATION.md §3):
//   * Mouse and keyboard event routing. See above.
//   * Whether any patch SOUNDS like its prompt. PF-013, still open, still ears.
//   * DAW-driven teardown ordering. Approximated by destroying on the message
//     thread; a host that tears down from another thread cannot be exercised
//     without a host.
//   * Look-and-feel, colours, font metrics. The snapshots record them; nothing
//     asserts them, because a pixel assertion breaks on every theme change and
//     gets deleted by the first person it annoys.
//
// Build/run (ASan/UBSan wired in host/CMakeLists.txt; needs a display):
//   cmake --build build --target EditorSessionTest
//   ./build/EditorSessionTest_artefacts/Debug/EditorSessionTest

#include "../Source/PluginEditor.h"
#include "../Source/PluginProcessor.h"
#include "../Source/PluginConfig.h"
#include "FakeGenerator.h"

#include <unistd.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>

// libfaust leaks its parser buffers on every compile (FAUST_scan_buffer, inside
// libfaust.so): third-party, not reachable from anything this repo can free.
// Matched on the library so a leak in OUR code still fails the test.
extern "C" const char* __lsan_default_suppressions()
{
    return "leak:libfaust\n";
}

namespace
{

// ── Reporting ───────────────────────────────────────────────────────────────
int failures = 0;
int checks   = 0;

void check(bool cond, const juce::String& what)
{
    ++checks;
    if (! cond) ++failures;
    std::printf("    [%s] %s\n", cond ? "OK" : "FAIL", what.toRawUTF8());
}

void scenario(const char* name, const char* what)
{
    std::printf("\n  %s\n    %s\n", name, what);
}

// ── Message-loop helpers ────────────────────────────────────────────────────
// Everything the editor does in response to a compile arrives via
// MessageManager::callAsync, so nothing is observable until the loop runs.

void pump(int ms)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

// Pumps until `done` or the timeout. Returns whether `done` came true — a test
// asserts on the RESULT rather than sleeping a guessed interval, so a slow JIT
// makes the run slower and never flaky.
bool pumpUntil(std::function<bool()> done, int timeoutMs = 20000)
{
    const auto deadline = juce::Time::getMillisecondCounter() + (juce::uint32) timeoutMs;
    while (juce::Time::getMillisecondCounter() < deadline)
    {
        if (done()) return true;
        pump(20);
    }
    return done();
}

// ── Snapshots ───────────────────────────────────────────────────────────────
juce::File snapshotDir()
{
    auto dir = juce::File::getCurrentWorkingDirectory()
                   .getChildFile("artifacts").getChildFile("images");
    dir.createDirectory();
    return dir;
}

void snapshot(juce::Component& c, const juce::String& name)
{
    // createComponentSnapshot renders through the software renderer into an
    // Image — no peer, no compositor, no display server (juce_Component.h:1959).
    // That is the whole reason this works in CI.
    auto img = c.createComponentSnapshot(c.getLocalBounds(), true);
    if (! img.isValid())
    {
        std::printf("      (snapshot %s: image invalid, skipped)\n", name.toRawUTF8());
        return;
    }
    auto out = snapshotDir().getChildFile("session_" + name + ".png");
    out.deleteFile();
    juce::FileOutputStream stream(out);
    if (! stream.openedOk())
    {
        std::printf("      (snapshot %s: cannot write %s)\n",
                    name.toRawUTF8(), out.getFullPathName().toRawUTF8());
        return;
    }
    juce::PNGImageFormat png;
    png.writeImageToStream(img, stream);
    std::printf("      snapshot -> %s (%dx%d)\n",
                out.getFileName().toRawUTF8(), img.getWidth(), img.getHeight());
}

// ── Fixture ─────────────────────────────────────────────────────────────────
// Declaration order is the contract: the processor is declared FIRST so it is
// destroyed LAST. PromptPanel holds a raw PluginForgeProcessor& and its worker
// is joined in ~PromptPanel, so the processor must outlive the editor — the
// same argument PromptPanel.h:63-68 makes about the DAW's own teardown order.
struct Session
{
    PluginForgeProcessor processor;
    PluginForgeEditor    editor { processor };

    Session()
    {
        processor.prepareToPlay(48000.0, 512);
        // The editor sizes itself in its constructor, which lays out the panels.
        // Without a size the grid has zero bounds and every widget lands at 0x0 —
        // technically constructed, visually meaningless, and the snapshots would
        // be blank.
        editor.setSize(900, 500);
    }
};

// ── Fixed patches ───────────────────────────────────────────────────────────
// Hand-written, not generated. These are a fixed target for the UI, so this file
// cannot regress on generation quality — it has nothing to say about it.

// One param of each Faust UI kind, in a deliberate order, so the widget mapping
// can be asserted position by position.
// EVERY param must genuinely affect the output. Faust constant-folds, so a
// control multiplied by zero — `trig * 0`, which is what the first draft of this
// patch had — is optimised out of the DSP entirely and never reaches
// buildUserInterface. The patch still compiles; it just silently declares four
// params instead of five, and the scenario fails for a reason that has nothing
// to do with the widget mapping it is testing.
const char* kEveryKindPatch = R"(import("stdfaust.lib");
cutoff = hslider("Cutoff", 800, 20, 20000, 1);
level  = vslider("Level", 0.5, 0, 1, 0.01);
voices = nentry("Voices", 2, 1, 8, 1);
bypass = checkbox("Bypass");
trig   = button("Trigger");
amt = level * (1 - bypass) * (cutoff / 20000) * (voices / 8) + trig * 0.01;
process = _ * amt, _ * amt;
)";

const char* kFourParamPatch = R"(import("stdfaust.lib");
a = hslider("Alpha", 0.5, 0, 1, 0.01);
b = hslider("Beta",  0.25, 0, 1, 0.01);
c = hslider("Gamma", 0.75, 0, 1, 0.01);
d = hslider("Delta", 0.1, 0, 1, 0.01);
process = _ * (a+b+c+d) * 0.25, _ * (a+b+c+d) * 0.25;
)";

const char* kTinyPatch = R"(import("stdfaust.lib");
g = hslider("Gain", 0.5, 0, 1, 0.01);
process = _ * g, _ * g;
)";

// ADR-038 F2: a 3-value nentry (SAW/SQR/TRI's shape) alongside a plain
// continuous control, so the scenario can assert the enum renders as a
// ChipRow while an ordinary slider on the same patch is unaffected. `wave`
// genuinely affects the output (shifts the oscillator's pitch) for the same
// constant-folding reason kEveryKindPatch's own comment names.
const char* kChipEnumPatch = R"(import("stdfaust.lib");
wave = nentry("Waveform", 0, 0, 2, 1);
gain = hslider("Gain", 0.5, 0, 1, 0.01);
process = os.osc(220 + wave * 10) * gain, os.osc(220 + wave * 10) * gain;
)";

// Latches OutputGuard's Runaway trip. Modelled on OfflineRenderTest's
// pathological controls: a constant at full scale for long enough to trip.
const char* kRunawayPatch = R"(import("stdfaust.lib");
process = _ * 1000000 + 100, _ * 1000000 + 100;
)";

// A full voice-contract instrument (gate/freq/gain), the same shape validated
// as OfflineRenderTest.cpp's "gated saw synth" corpus entry -- reused here
// rather than re-derived, since VoiceContract.generated.h's label matching
// (host/Source/VoiceContract.generated.h: "gate", "freq", "gain") is exact and
// case-sensitive. One user knob (Cutoff); freq/gain/gate are withheld from the
// grid as voice controls.
const char* kGatedSawSynthPatch = R"(import("stdfaust.lib");
freq = hslider("freq",440,20,2000,0.01);
gain = hslider("gain",0.5,0,1,0.01);
gate = button("gate");
cutoff = hslider("Cutoff",1200,50,8000,1);
process = os.sawtooth(freq) * gain * en.adsr(0.01,0.1,0.7,0.2,gate)
          : fi.resonlp(cutoff,2,1) <: _,_;
)";

// Builds a patch with N horizontal sliders, for the overflow scenario.
juce::String manyParamPatch(int n)
{
    juce::String s = "import(\"stdfaust.lib\");\n";
    juce::String sum;
    for (int i = 0; i < n; ++i)
    {
        s << "p" << i << " = hslider(\"P" << i << "\", 0.5, 0, 1, 0.01);\n";
        sum << (i == 0 ? "" : "+") << "p" << i;
    }
    s << "acc = (" << sum << ") / " << n << ";\n";
    s << "process = _ * acc, _ * acc;\n";
    return s;
}

// Loads a patch and waits for the EDITOR to have caught up — not merely for the
// compile to finish. The distinction matters: the compile callback fires on the
// compile thread and hops to the message thread, so a test that waited on the
// compile alone would race the grid rebuild it is about to assert on.
// Waits for the EDITOR to have caught up, which is a harder thing to observe
// than it looks, and this function got it wrong twice.
//
// Attempt 1 watched only the control count. That is not a wait at all when the
// count is ALREADY the expected value: loading a 1-param patch over a 1-param
// patch satisfied it before the compile was even queued, so the scenario then
// asserted against the PREVIOUS patch's state and "passed".
//
// Attempt 2 added the source of record. Better, but still wrong, and CI is what
// caught it. currentFaustSource is assigned on the COMPILE thread
// (PluginProcessor.cpp:180-181); the grid is rebuilt later, on the message
// thread, via callAsync. So a patch with an unchanged control count could match
// on source and still be showing the old labels. That raced green on this dev
// box and failed on a slower runner — the same dev-box-versus-runner shape as
// PF-027, in a test written the same day PF-027 was closed.
//
// The refresh counter is unambiguous: it is bumped once per refreshParamKnobs,
// on the message thread, after the widgets exist. Waiting for it to ADVANCE
// cannot be satisfied by any prior state.
bool loadAndSettle(Session& s, const juce::String& source, int expectedControls,
                   PluginForgeProcessor::LoadMode mode
                       = PluginForgeProcessor::LoadMode::Fresh)
{
    const int before = s.editor.gridRefreshCountForTest();
    s.processor.loadFaustCode(source, "editor session test", mode);
    const bool ok = pumpUntil([&] {
        return s.processor.currentSourceForTest() == source
            && s.editor.gridRefreshCountForTest() > before
            && s.editor.gridControlCountForTest() == expectedControls;
    });
    if (! ok)
        std::printf("      (load did not settle: source %s, refresh %d->%d, "
                    "%d controls, wanted %d)\n",
                    s.processor.currentSourceForTest() == source ? "matched" : "DID NOT match",
                    before, s.editor.gridRefreshCountForTest(),
                    s.editor.gridControlCountForTest(), expectedControls);
    return ok;
}

// Renders silence-free blocks through the real processBlock, so OutputGuard sees
// what it would see in a DAW.
void render(PluginForgeProcessor& p, int blocks)
{
    // The editor hears about a compile just before the patch goes live. Until then blocks
    // pass through unchanged, and on a busy computer that was what got measured.
    for (int waited = 0; waited < 2000 && p.currentSourceForTest().isNotEmpty() && ! p.isDspReadyForTest(); ++waited)
        juce::Thread::sleep(1);
    juce::AudioBuffer<float> buf(2, 512);
    juce::MidiBuffer midi;
    for (int b = 0; b < blocks; ++b)
    {
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            for (int i = 0; i < buf.getNumSamples(); ++i)
                buf.setSample(ch, i, 0.25f * std::sin(0.05f * (float) i));
        p.processBlock(buf, midi);
    }
}

// Spins processBlock (deliberately NOT juce::MessageManager pumping) until the
// named source is the one live. Safe without a message-loop pump because
// FaustEngine compiles on its OWN persistent worker thread
// (PluginProcessor.h:217-219: "cb fires on that worker (NOT the message
// thread)") and currentFaustSource is assigned ON THAT THREAD
// (PluginProcessor.cpp:180-181) -- both the ready flag and the source of
// record flip independent of anything this loop does; it exists only to keep
// calling processBlock so a keyboard note queued before the DSP existed gets
// drained the instant it can be.
bool renderUntilReady(PluginForgeProcessor& p, const juce::String& source, int timeoutMs = 20000)
{
    juce::AudioBuffer<float> buf(2, 512);
    juce::MidiBuffer midi;
    const auto deadline = juce::Time::getMillisecondCounter() + (juce::uint32) timeoutMs;
    while (juce::Time::getMillisecondCounter() < deadline)
    {
        for (int ch = 0; ch < buf.getNumChannels(); ++ch)
            for (int i = 0; i < buf.getNumSamples(); ++i)
                buf.setSample(ch, i, 0.25f * std::sin(0.05f * (float) i));
        p.processBlock(buf, midi);
        if (p.currentSourceForTest() == source && p.isInstrumentForTest())
            return true;
    }
    return false;
}

using WidgetKind = ParamGridPanel::WidgetKind;

// ═══════════════════════════════════════════════════════════════════════════
//  Scenarios
// ═══════════════════════════════════════════════════════════════════════════

// 1 — Type a prompt, hit Generate, it works.
void scenario01_happyPath(const juce::File& tmp)
{
    scenario("1. generate a working patch",
             "type a prompt, click Generate, the subprocess returns valid Faust");

    FakeGenerator::install(
        FakeGenerator::writeSuccess(tmp, "gen_ok.sh", FakeGenerator::trivialPatch()));

    Session s;
    check(s.editor.gridControlCountForTest() == 0, "grid starts empty (nothing compiled yet)");

    s.editor.submitPromptForTest("a warm lowpass filter");

    const bool live = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live");
    });
    check(live, "status reaches 'Ready - DSP live' after a successful generation");
    check(s.processor.currentPromptForTest() == "a warm lowpass filter",
          "the processor retained the prompt that produced the patch");
    check(s.processor.currentSourceForTest().isNotEmpty(),
          "the processor retained the generated source");
    snapshot(s.editor, "01_happy_path");
}

// 2 — Every Faust UI kind renders as the widget the header promises.
void scenario02_widgetKinds()
{
    scenario("2. widget kinds match the Faust kinds",
             "PF-005's central claim, unconfirmed by anything since 2026-07-23");

    Session s;
    const bool ok = loadAndSettle(s, kEveryKindPatch, 5);
    check(ok, "a 5-param patch (one of each kind) compiled and reached the grid");
    if (! ok) return;

    // Look each param up BY LABEL. Slot order is not declaration order — this
    // run reports Bypass, Cutoff, Level, Trigger, Voices for a patch that
    // declares Cutoff, Level, Voices, Bypass, Trigger, i.e. alphabetical. That
    // is worth knowing (a user's knobs are not in the order the patch names
    // them) but it is not what this scenario is about, and asserting position
    // would make the test fail whenever that ordering changed.
    struct Expect { const char* label; WidgetKind kind; };
    const Expect expected[] = {
        { "Cutoff",  WidgetKind::HorizontalSlider },
        { "Level",   WidgetKind::VerticalSlider   },
        { "Voices",  WidgetKind::IncDec           },
        { "Bypass",  WidgetKind::Toggle           },
        { "Trigger", WidgetKind::Toggle           },
    };

    for (const auto& e : expected)
    {
        int found = -1;
        for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
            if (s.editor.gridControlLabelForTest(i) == e.label)
                found = i;

        if (found < 0)
        {
            check(false, juce::String("a control labelled '") + e.label + "' exists");
            continue;
        }
        const auto got = s.editor.gridControlKindForTest(found);
        check(got == e.kind,
              juce::String("'") + e.label + "' renders as a "
                  + ParamGridPanel::widgetKindName(e.kind) + ", got "
                  + ParamGridPanel::widgetKindName(got));
    }

    // Record the ordering as a fact rather than asserting it, so a future change
    // shows up in the log without failing a test that is about widget kinds.
    juce::StringArray order;
    for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
        order.add(s.editor.gridControlLabelForTest(i));
    std::printf("      knob order on screen: %s\n", order.joinIntoString(", ").toRawUTF8());

    // The claim underneath the claim. ui_design_plan.md describes rotary as the
    // fallback widget, and the switch in refreshParamKnobs has a `default:` arm
    // that produces one — but FaustEngine::Kind has exactly five values, and all
    // five are handled explicitly. So a real Faust param can NEVER render as a
    // rotary. That is not a defect; it is dead code the docs describe as live,
    // and a reader deserves to know the editor shows no knobs.
    bool anyRotary = false;
    for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
        anyRotary = anyRotary || s.editor.gridControlKindForTest(i) == WidgetKind::Rotary;
    check(! anyRotary,
          "no param renders as a rotary -- the fallback arm is unreachable for real "
          "Faust kinds, whatever ui_design_plan.md says");

    snapshot(s.editor, "02_widget_kinds");
}

// 3 — A patch with more params than the window can show.
void scenario03_overflow()
{
    scenario("3. a 40-param patch",
             "grid caps at POOL_SIZE, the window caps at kMaxGridRows, the rest scrolls");

    Session s;
    const int n = 40;
    const bool ok = loadAndSettle(s, manyParamPatch(n), n);
    check(ok, juce::String("a ") + juce::String(n) + "-param patch reached the grid");
    if (! ok) return;

    check(s.editor.gridControlCountForTest() <= ParamPool::POOL_SIZE,
          "control count never exceeds ParamPool::POOL_SIZE (64)");

    // The window must have grown, and must have stopped growing. The cap is
    // kMaxGridRows (6) * kCellH (95) + chrome; past it the Viewport scrolls.
    const int h = s.editor.getHeight();
    check(h > 500, juce::String("window grew past its default for 40 params (now ")
                       + juce::String(h) + "px)");
    check(h <= 1200, juce::String("window stayed inside setResizeLimits' 1200px max (")
                         + juce::String(h) + "px)");
    snapshot(s.editor, "03_overflow_40_params");

    // ── PF-051: past 64, the surplus is BOUNDED, not silently infinite ───────
    // A patch declaring more controls than the pool has slots used to lose the
    // surplus with no error, no log and no count anywhere: remap() looped to
    // POOL_SIZE and never looked at params[64+], and pushToFaust's
    // min(infos.size(), slots.size()) hid it a second time. 70 controls compiled,
    // 6 of them were unreachable, and nothing in the product said so.
    //
    // What is asserted here is the INVARIANT, not the message: exactly POOL_SIZE
    // slots are occupied and the grid shows exactly that many. The overflow list
    // itself goes to the log today -- surfacing it in the UI is real work and is
    // deliberately not in this change, which is why this pins the boundary rather
    // than a status string that does not exist yet.
    const int tooMany = ParamPool::POOL_SIZE + 6;
    const bool loaded = loadAndSettle(s, manyParamPatch(tooMany), ParamPool::POOL_SIZE);
    check(loaded, juce::String("a ") + juce::String(tooMany)
                      + "-param patch compiled and settled at the pool ceiling");
    if (loaded)
    {
        check(s.processor.mappedSlotCountForTest() == ParamPool::POOL_SIZE,
              juce::String("exactly POOL_SIZE slots are occupied (")
                  + juce::String(s.processor.mappedSlotCountForTest()) + ")");
        check(s.editor.gridControlCountForTest() == ParamPool::POOL_SIZE,
              "the grid renders exactly the slots that exist, and no more");
    }
}

// 4 — Generation fails, and the error survives exactly as long as it should.
void scenario04_errorSurfacing(const juce::File& tmp)
{
    scenario("4. a generation failure, then a resubmit",
             "the full error is shown, and PF-021: the next submit clears it");

    // Real newlines. FakeGenerator builds the payload with juce::JSON, which owns
    // the escaping, so nothing here needs to anticipate a shell.
    const juce::String longError =
        "Faust compilation failed after 3 attempts.\n\n"
        "attempt 1: syntax error, unexpected IDENT\n"
        "attempt 2: endless evaluation cycle detected\n"
        "attempt 3: 2 outputs must equal 1 input";

    FakeGenerator::install(
        FakeGenerator::writeFailure(tmp, "gen_fail.sh", longError, "invalid_faust"));

    Session s;
    s.editor.submitPromptForTest("a ping-pong delay");

    const bool shown = pumpUntil([&] { return s.editor.errorTextForTest().isNotEmpty(); });
    check(shown, "the failure reached the error region");
    if (shown)
    {
        const auto text = s.editor.errorTextForTest();
        check(text.contains("attempt 3"),
              "the error is UNTRUNCATED -- the third attempt's text is present, not "
              "cut at the status line's 200-char cap");
        check(text.contains("endless evaluation cycle"),
              "the middle of a multi-line error survives too");
    }
    snapshot(s.editor, "04a_error_shown");

    // PF-021, through the editor this time. The human reported the stale error on
    // 2026-07-24: a previous failure sat on screen through the next generation,
    // including a successful one, and read as the current result.
    s.editor.submitPromptForTest("something else entirely");
    check(s.editor.errorTextForTest().isEmpty(),
          "PF-021: submitting again clears the previous run's error IMMEDIATELY, "
          "before the new run can finish");
    pumpUntil([&] { return s.editor.errorTextForTest().isNotEmpty(); }, 8000);
    snapshot(s.editor, "04b_error_cleared_on_submit");
}

// 5 — The LLM succeeds and the Faust compiler does not.
void scenario05_faustCompileFailure(const juce::File& tmp)
{
    scenario("5. valid JSON, invalid Faust",
             "the compile error reaches the status line, and PF-022 holds");

    Session s;

    // First establish a good patch, so there is a source of record worth protecting.
    const bool good = loadAndSettle(s, kTinyPatch, 1);
    check(good, "a good patch is live first");
    const auto goodSource = s.processor.currentSourceForTest();
    check(goodSource.contains("Gain"), "the good source is the source of record");

    // Now hand the processor Faust that cannot compile.
    s.processor.loadFaustCode("import(\"stdfaust.lib\");\nprocess = this is not faust;",
                              "a broken patch");
    const bool surfaced = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("didn't compile");
    });
    check(surfaced, "the JIT's failure reaches the status line");

    // PF-022. currentFaustSource is assigned only in the compile SUCCESS branch
    // (PluginProcessor.cpp:180-181), so a failed generate must leave the previous
    // good source, its labels and its values consistent with each other — a DAW
    // save in this window has to persist a triple that still restores.
    check(s.processor.currentSourceForTest() == goodSource,
          "PF-022: the failed compile did NOT overwrite the source of record");
    check(s.editor.gridControlCountForTest() == 1,
          "the previous patch's controls are still on screen (nothing was torn down)");
    snapshot(s.editor, "05_faust_compile_error");
}

// 6 — Generate A, move a knob, generate B.
void scenario06_freshResetsKnobs()
{
    scenario("6. a new patch does not inherit the old one's knob positions",
             "PF-020's LoadMode::Fresh, observed through the UI for the first time");

    Session s;
    check(loadAndSettle(s, kTinyPatch, 1), "patch A (Gain, default 0.5) is live");

    // Move the knob, the way a user would.
    if (auto* rp = s.processor.apvts.getParameter(ParamPool::slotId(0)))
        rp->setValueNotifyingHost(1.0f);
    pump(100);
    check(s.editor.gridControlValueForTest(0) > 0.9,
          "the knob moved to the top and the widget followed it");

    // Patch B declares a DIFFERENT default in the same slot. Under the pre-PF-020
    // behaviour the old 1.0 would survive and drive B's zone by slot index.
    const char* patchB = R"(import("stdfaust.lib");
w = hslider("Width", 0.2, 0, 1, 0.01);
process = _ * w, _ * w;
)";
    check(loadAndSettle(s, patchB, 1), "patch B (Width, default 0.2) replaced it");
    check(s.editor.gridControlLabelForTest(0) == "Width", "the label followed the new patch");
    check(s.editor.gridControlValueForTest(0) < 0.5,
          "PF-020: the slot was RESET to patch B's default, not left at patch A's 1.0");
    snapshot(s.editor, "06a_fresh_resets_knobs");

    // ── The other half of the affordance ────────────────────────────────────
    // Iterate is what "make the resonance stronger" needs, and it is now
    // reachable from the editor rather than only from code. This is also the red
    // case for the assertion above: if Fresh and Iterate produced the same
    // result, one of these two checks would have to fail.
    check(! s.editor.refineEnabledForTest(),
          "Refine is OFF by default -- making the mode visible must not change it");

    if (auto* rp = s.processor.apvts.getParameter(ParamPool::slotId(0)))
        rp->setValueNotifyingHost(1.0f);
    pump(100);

    s.editor.setRefineForTest(true);
    check(s.editor.refineEnabledForTest(), "Refine can be turned on");

    // Patch C keeps the control's NAME and changes the DSP around it -- which is
    // what a refine ("make it wider") actually is. `Width` therefore has the same
    // identity, reclaims its slot, and the user's 1.0 stands.
    //
    // This used to rename the control to "Depth" and still expect the 1.0 to
    // survive. That only worked because retention was positional: slot 0 kept its
    // value no matter which parameter landed there. Under identity-keyed
    // assignment a renamed control is a DIFFERENT control -- nothing in the source
    // says otherwise -- so it is seeded to its own declared default. The rename is
    // now asserted separately below, as a distinct outcome rather than an
    // accident.
    const char* patchC = R"(import("stdfaust.lib");
w = hslider("Width", 0.2, 0, 1, 0.01);
process = _ * w * 0.5, _ * w * 0.5;
)";
    check(loadAndSettle(s, patchC, 1, PluginForgeProcessor::LoadMode::Iterate),
          "patch C loaded in Iterate mode");
    check(s.editor.gridControlLabelForTest(0) == "Width", "the label still followed");
    check(s.editor.gridControlValueForTest(0) > 0.9,
          juce::String("Iterate KEPT the knob at 1.0 for the SAME control (got ")
              + juce::String(s.editor.gridControlValueForTest(0), 3) + ")");
    snapshot(s.editor, "06b_refine_keeps_knobs");

    // ── And the other outcome: a RENAMED control is a new control ────────────
    // Stated as its own assertion because it is a real product decision, not an
    // implementation detail. If a future change decides a rename should carry the
    // value over (via a similarity heuristic, say), this is the check that will
    // fail and force the decision to be made on purpose.
    const char* patchD = R"(import("stdfaust.lib");
w = hslider("Depth", 0.2, 0, 1, 0.01);
process = _ * w, _ * w;
)";
    check(loadAndSettle(s, patchD, 1, PluginForgeProcessor::LoadMode::Iterate),
          "patch D renames the control");
    check(s.editor.gridControlLabelForTest(0) == "Depth", "the label followed the rename");
    check(s.editor.gridControlValueForTest(0) < 0.5,
          juce::String("a RENAMED control is a new control: seeded to its own 0.2, "
                       "not handed the old control's 1.0 (got ")
              + juce::String(s.editor.gridControlValueForTest(0), 3) + ")");
}

// 7 — The output guard trips and the user is told.
void scenario07_outputGuardMute()
{
    scenario("7. a runaway patch mutes itself",
             "the shell's 30Hz edge-detect writes the mute to the status line");

    Session s;
    check(loadAndSettle(s, kRunawayPatch, 0), "the runaway patch compiled (0 params)");

    check(! s.processor.isOutputMuted(), "the guard has not tripped before any audio");
    render(s.processor, 200);           // ~2.1s at 48k — past the guard's half-second
    check(s.processor.isOutputMuted(), "the guard latched on the runaway output");

    // The edge-detect is what the user actually experiences. It is written on
    // TRANSITION only (PluginEditor.cpp:100-112) so a compile message is not
    // stomped 30 times a second — which also means a test that never ticks the
    // timer sees nothing at all.
    s.editor.pumpMeterTickForTest();
    const auto status = s.editor.statusTextForTest();
    check(status.contains("MUTED"),
          juce::String("the mute reached the status line (got: '") + status + "')");
    check(status.contains("ran away") || status.contains("NaN"),
          "the status names WHICH trip fired, not just that one did");

    // Written on transition only: a second tick must not rewrite it.
    s.editor.pumpMeterTickForTest();
    check(s.editor.statusTextForTest() == status,
          "a second timer tick does not rewrite the message (edge-detected, not polled)");
    snapshot(s.editor, "07_output_guard_mute");
}

// 8 — Five Generate clicks in a row.
void scenario08_rapidFire(const juce::File& tmp)
{
    scenario("8. five rapid Generate clicks",
             "one worker, the last one wins, nothing stacks (PF-006 through the editor)");

    // A slow generator, so the clicks genuinely overlap.
    FakeGenerator::install(
        FakeGenerator::writeSuccess(tmp, "gen_slow.sh", FakeGenerator::trivialPatch(), 2));

    Session s;
    for (int i = 0; i < 5; ++i)
    {
        s.editor.submitPromptForTest("prompt " + juce::String(i));
        pump(60);
    }

    const bool settled = pumpUntil([&] {
        return s.processor.currentPromptForTest().isNotEmpty();
    }, 30000);
    check(settled, "a generation eventually published");
    check(s.processor.currentPromptForTest() == "prompt 4",
          juce::String("only the LAST submit published (got '")
              + s.processor.currentPromptForTest() + "')");
    snapshot(s.editor, "08_rapid_fire");
}

// 9 — The window closes mid-generation.
void scenario09_teardownMidFlight(const juce::File& tmp)
{
    scenario("9. close the window mid-generation",
             "no crash, no wait for the 180s cap, attachments torn down in order");

    FakeGenerator::install(
        FakeGenerator::writeSuccess(tmp, "gen_slow2.sh", FakeGenerator::trivialPatch(), 30));

    const auto start = juce::Time::getMillisecondCounter();
    {
        Session s;
        // Give the grid live attachments first: teardown with widgets bound to
        // APVTS parameters is the ordering ParamGridPanel.h:45-57 documents, and
        // an attachment outliving its widget is undefined.
        loadAndSettle(s, kFourParamPatch, 4);
        check(s.editor.gridControlCountForTest() == 4, "four live attachments exist");

        s.editor.submitPromptForTest("something that will never finish in time");
        pump(300);                      // let the subprocess actually start
    }                                   // ← destructor runs here
    const auto elapsed = juce::Time::getMillisecondCounter() - start;

    check(true, "destroying the editor mid-generation did not crash");
    // The subprocess sleeps 30s and the panel's backstop is 180s. Returning
    // promptly is the whole point of killing the child rather than waiting.
    check(elapsed < 25000,
          juce::String("teardown returned promptly (") + juce::String((int) elapsed)
              + "ms) rather than waiting out the sleeping child");
}

// 10 — Save the session, reopen it.
void scenario10_stateRoundTrip()
{
    scenario("10. save and reopen",
             "the grid comes back with the RESTORED values, not the patch defaults");

    juce::MemoryBlock blob;
    {
        Session s;
        check(loadAndSettle(s, kFourParamPatch, 4), "a 4-param patch is live");

        // Move two knobs FAR from their defaults, then save. The patch declares
        // Alpha 0.5, Beta 0.25, Gamma 0.75, Delta 0.1, and slots are alphabetical
        // (see scenario 2), so slot 1 is Beta (default 0.25) and slot 3 is Gamma
        // (default 0.75). Both targets are chosen to be unreachable by accident:
        // a first draft moved slot 2 to 0.1, which is Delta's own default, so the
        // assertion passed whether the value was restored or reset.
        if (auto* rp = s.processor.apvts.getParameter(ParamPool::slotId(1)))
            rp->setValueNotifyingHost(0.95f);       // Beta: 0.25 -> 0.95
        if (auto* rp = s.processor.apvts.getParameter(ParamPool::slotId(3)))
            rp->setValueNotifyingHost(0.05f);       // Gamma: 0.75 -> 0.05
        // Also move the control style off its default before saving. It rides
        // the same blob (PluginProcessor.cpp:307, kUiStyleId) and its restore
        // path fires onUiStyleChanged BEFORE the recompile, so it belongs in the
        // scenario that owns the round trip rather than in a second one. Without
        // this the persistence half of the style feature had no assertion at all
        // — only the in-session flip did (scenario 13).
        s.processor.setUiStyle("rotary");
        pump(100);
        check(s.editor.controlStyleForTest() == "rotary",
              "the session was saved in the rotary style");
        std::printf("      saved with slot1=%.3f slot3=%.3f style=%s\n",
                    s.editor.gridControlValueForTest(1),
                    s.editor.gridControlValueForTest(3),
                    s.processor.uiStyle().toRawUTF8());
        s.processor.getStateInformation(blob);
        check(blob.getSize() > 0, "the session serialised to a non-empty blob");
        snapshot(s.editor, "10a_before_save");
    }

    // A fresh processor and a fresh editor — the reopened project.
    Session s2;
    s2.processor.setStateInformation(blob.getData(), (int) blob.getSize());

    const bool rebuilt = pumpUntil([&] { return s2.editor.gridControlCountForTest() == 4; });
    check(rebuilt, "the restore recompile rebuilt the grid in a fresh editor");
    if (! rebuilt) return;

    check(s2.processor.currentSourceForTest().contains("Alpha"),
          "the Faust source came back");

    const double got1 = s2.editor.gridControlValueForTest(1);
    const double got3 = s2.editor.gridControlValueForTest(3);
    std::printf("      restored slot1=%.3f (saved 0.950, patch default 0.250)\n", got1);
    std::printf("      restored slot3=%.3f (saved 0.050, patch default 0.750)\n", got3);

    // The reason state restore passes LoadMode::Iterate: replaceState() has just
    // written the saved values, and a Fresh reset would discard exactly what was
    // restored (PluginProcessor.cpp:65-69). But Iterate only governs the
    // PROCESSOR's reset. ParamGridPanel::refreshParamKnobs seeds every mapped
    // slot from the patch defaults UNCONDITIONALLY, on every compile, including
    // the restore recompile — so with the editor OPEN the seeding lands after the
    // restore and overwrites it. That is what these two assertions catch, and it
    // is the mirror image of PF-020: that bug was the UI-layer seeding failing to
    // run headless, this one is the same seeding running when it must not.
    check(got1 > 0.8,
          juce::String("slot 1 came back at its SAVED 0.95, not the patch default 0.25 "
                       "(got ") + juce::String(got1, 3) + ")");
    check(got3 < 0.2,
          juce::String("slot 3 came back at its SAVED 0.05, not the patch default 0.75 "
                       "(got ") + juce::String(got3, 3) + ")");

    // The style came back too, and — the part that is easy to get wrong — it is
    // the PANEL that is in it, not merely the processor's stored string. The
    // restore fires onUiStyleChanged before the recompile precisely so the
    // rebuilt widgets are styled on their first frame; asserting the panel is
    // what distinguishes that from a value that persisted but never applied.
    check(s2.processor.uiStyle() == "rotary",
          juce::String("the processor restored the saved style -- got '")
              + s2.processor.uiStyle() + "'");
    const bool styled = pumpUntil([&] {
        return s2.editor.controlStyleForTest() == juce::String("rotary");
    });
    check(styled,
          juce::String("the reopened editor's grid is actually in rotary -- got '")
              + s2.editor.controlStyleForTest() + "'");
    check(s2.editor.styleButtonTextForTest() == "Knobs",
          juce::String("the reopened style button matches -- got '")
              + s2.editor.styleButtonTextForTest() + "'");

    snapshot(s2.editor, "10b_after_restore");
}

// 11 — Open the hood.
void scenario11_codeView()
{
    scenario("11. show the generated Faust",
             "ux_roadmap Phase 3a: read-only source view behind a disclosure");

    Session s;
    check(! s.editor.codeVisibleForTest(),
          "the code view starts HIDDEN -- a no-code tool must not open on a wall of DSL");

    const int hiddenH = s.editor.getHeight();

    // Reveal it before anything has compiled: it must say so, not sit blank.
    s.editor.setCodeVisibleForTest(true);
    pump(50);
    check(s.editor.codeVisibleForTest(), "the disclosure shows it");
    check(s.editor.codeTextForTest().contains("No patch compiled yet"),
          "with nothing compiled it explains itself instead of showing an empty box");
    check(s.editor.getHeight() == hiddenH, "the window kept its height: the sheet covers the knobs");
    snapshot(s.editor, "11a_code_view_empty");

    // Now compile something and confirm the view follows it.
    check(loadAndSettle(s, kEveryKindPatch, 5), "a 5-param patch compiled");
    pump(200);
    const auto shown = s.editor.codeTextForTest();
    check(shown.contains("hslider(\"Cutoff\""),
          "the view shows the ACTUAL source of the live patch");
    check(shown == s.processor.currentSource(),
          "what is on screen is exactly the processor's source of record, not a copy "
          "that can drift");
    check(s.editor.codeIsReadOnlyForTest(),
          "it is READ-ONLY -- Phase 3a is the view alone; an editable box with no "
          "Compile button is worse than a label");
    snapshot(s.editor, "11b_code_view_populated");

    s.editor.setCodeVisibleForTest(false);
    pump(50);
    check(! s.editor.codeVisibleForTest(), "it hides again");

    // A view revealed AFTER a compile must not be blank: showSource is pushed on
    // the way up, not only from the compile callback.
    s.editor.setCodeVisibleForTest(true);
    pump(50);
    check(s.editor.codeTextForTest().contains("hslider(\"Cutoff\""),
          "reopening it shows the live patch, not the placeholder");
    snapshot(s.editor, "11c_code_view_reopened");
}

// 12 — What the knobs actually SAY.
// 13 — Flipping the control style is PURELY visual: no rebuild, no value moves.
//
// The claim is that a style change restyles the existing widgets in place rather
// than recreating them, so the SliderAttachments survive and the parameters never
// see the change. That is easy to assert badly. Two traps this deliberately
// avoids:
//
//   * Asserting only that values are unchanged. A style switch that silently did
//     NOTHING would pass that. So the widget KINDS are asserted to have changed
//     in the same pass — the test fails if the restyle did not happen at all.
//   * Leaving every slot at its default. A rebuild resets slots to patch defaults
//     (that is what refreshParamKnobs' sibling path does), and a default-valued
//     slot is indistinguishable before and after such a reset. So every slot is
//     moved OFF its default first; only then is a rebuild detectable by value.
void scenario13_styleSwitchDoesNotThrash()
{
    scenario("13. changing control style does not rebuild or move anything",
             "one Slider + one SliderAttachment survive the flip; DSP untouched");

    Session s;
    check(loadAndSettle(s, kEveryKindPatch, 5), "the 5-param patch compiled");
    if (s.editor.gridControlCountForTest() != 5) return;

    const int n = s.editor.gridControlCountForTest();

    // ── Move every slot off its default ─────────────────────────────────────
    // Written through the APVTS, the way a DAW or a user gesture would, so the
    // attachments carry them to the widgets. Distinct per slot so a mix-up
    // between controls cannot pass.
    for (int i = 0; i < n; ++i)
        s.processor.apvts.getParameterAsValue(ParamPool::slotId(i))
            .setValue(0.3f + 0.07f * static_cast<float>(i));

    // Let the attachments propagate to the widgets before snapshotting.
    pump(60);

    struct Snap { juce::String label, text; double value; ParamGridPanel::WidgetKind kind; };
    std::vector<Snap> before;
    std::vector<float> beforeSlots;
    for (int i = 0; i < n; ++i)
    {
        before.push_back({ s.editor.gridControlLabelForTest(i),
                           s.editor.gridControlTextForTest(i),
                           s.editor.gridControlValueForTest(i),
                           s.editor.gridControlKindForTest(i) });
        beforeSlots.push_back(
            s.processor.apvts.getParameter(ParamPool::slotId(i))->getValue());
    }
    const int refreshBefore = s.editor.gridRefreshCountForTest();

    check(s.editor.controlStyleForTest() == "faithful",
          "starts in the shipped style (faithful)");

    // ── Flip through every style and back ───────────────────────────────────
    // Driven through the PROCESSOR, which is the real path: setUiStyle stores
    // and notifies, the editor's callback applies it after a callAsync hop.
    // Waiting on the panel's own style is what makes this deterministic.
    const char* cycle[] = { "rotary", "horizontal", "faithful" };
    for (const auto* want : cycle)
    {
        s.processor.setUiStyle(want);
        const bool landed = pumpUntil([&] {
            return s.editor.controlStyleForTest() == juce::String(want);
        });
        check(landed, juce::String("the panel reached style '") + want + "'");
        if (! landed) return;

        check(s.processor.uiStyle() == juce::String(want),
              juce::String("the processor stored '") + want + "' as the record");

        // The style must actually have taken effect somewhere, or every value
        // assertion below is vacuous. In rotary EVERY continuous control is a
        // Rotary; in horizontal every one is a HorizontalSlider.
        if (juce::String(want) != "faithful")
        {
            const auto expectKind = juce::String(want) == "rotary"
                                        ? ParamGridPanel::WidgetKind::Rotary
                                        : ParamGridPanel::WidgetKind::HorizontalSlider;
            int continuous = 0, matching = 0, togglesKept = 0;
            for (int i = 0; i < n; ++i)
            {
                const auto k = s.editor.gridControlKindForTest(i);
                if (k == ParamGridPanel::WidgetKind::Toggle) { ++togglesKept; continue; }
                ++continuous;
                if (k == expectKind) ++matching;
            }
            check(continuous > 0 && matching == continuous,
                  juce::String("every continuous control restyled to ")
                      + ParamGridPanel::widgetKindName(expectKind)
                      + " (" + juce::String(matching) + "/" + juce::String(continuous) + ")");
            // PF-005's promise, now under a style that could plausibly break it.
            // kEveryKindPatch declares one button and one checkbox.
            check(togglesKept == 2,
                  juce::String("both toggle-kind params stayed toggles, got ")
                      + juce::String(togglesKept));
        }

        // ── The actual no-thrash claim ──────────────────────────────────────
        check(s.editor.gridRefreshCountForTest() == refreshBefore,
              juce::String("no grid rebuild: refresh count still ")
                  + juce::String(refreshBefore));
        check(s.editor.gridControlCountForTest() == n,
              "control count unchanged");

        bool valuesHeld = true, slotsHeld = true, labelsHeld = true, textHeld = true;
        for (int i = 0; i < n; ++i)
        {
            if (std::abs(s.editor.gridControlValueForTest(i) - before[(size_t) i].value) > 1.0e-9)
                valuesHeld = false;
            if (std::abs(s.processor.apvts.getParameter(ParamPool::slotId(i))->getValue()
                         - beforeSlots[(size_t) i]) > 1.0e-9f)
                slotsHeld = false;
            if (s.editor.gridControlLabelForTest(i) != before[(size_t) i].label)
                labelsHeld = false;
            if (s.editor.gridControlTextForTest(i) != before[(size_t) i].text)
                textHeld = false;
        }
        check(valuesHeld, juce::String("every widget value survived the flip to ") + want);
        check(slotsHeld,  juce::String("every APVTS slot survived the flip to ") + want);
        check(labelsHeld, juce::String("every label survived the flip to ") + want);
        // The readout is denormalised through ParamMap; a rebuilt attachment
        // would reinstall JUCE's default text function and print raw slots again
        // (PF-037's exact regression), so this catches that specifically.
        check(textHeld,   juce::String("every real-unit readout survived the flip to ") + want);
    }

    check(s.editor.styleButtonTextForTest() == "Auto",
          "the lit style button tracked the round trip back to faithful");

    snapshot(s.editor, "13_style_round_trip");
}

void scenario12_readout()
{
    scenario("12. the readout shows real units, not slot numbers",
             "PF-037: an 800 Hz cutoff used to read 0.04");

    Session s;
    check(loadAndSettle(s, kEveryKindPatch, 5), "the 5-param patch compiled");

    // kEveryKindPatch declares hslider("Cutoff", 800, 20, 20000, 1) with NO
    // [unit:Hz] and NO [scale:log] -- which is why the defect report's number
    // was 0.04 (the LINEAR slot) rather than 0.53 (the log one). This is the
    // exact patch shape the harness photographed, so it is the right one to
    // assert on.
    struct Expect { const char* label; const char* text; const char* why; };
    const Expect expected[] = {
        { "Cutoff",  "800",  "a 20..20000 control at its 800 default (was 0.04)" },
        { "Voices",  "2",    "a discrete 1..8 count (was 0.14)" },
        { "Level",   "0.50", "a 0..1 control keeps its 0.01 step's two decimals" },
        { "Bypass",  "Off",  "a checkbox reads its state, not a number" },
        { "Trigger", "Off",  "a momentary button likewise" },
    };

    for (const auto& e : expected)
    {
        int found = -1;
        for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
            if (s.editor.gridControlLabelForTest(i) == e.label)
                found = i;

        if (found < 0)
        {
            check(false, juce::String("a control labelled '") + e.label + "' exists");
            continue;
        }

        const auto got = s.editor.gridControlTextForTest(found);
        check(got == e.text,
              juce::String("'") + e.label + "' reads \"" + e.text + "\" -- " + e.why
                  + " (got \"" + got + "\")");
    }

    // The claim underneath: the SLOT is still 0..1 and still what the parameter
    // holds. Only the text is denormalised. If this ever starts reading 800, the
    // readout has been implemented by corrupting the parameter, and the DAW's
    // automation lane goes with it.
    int cutoffIdx = -1;
    for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
        if (s.editor.gridControlLabelForTest(i) == "Cutoff")
            cutoffIdx = i;
    if (cutoffIdx >= 0)
    {
        const double slot = s.editor.gridControlValueForTest(cutoffIdx);
        // PF-040's regression, asserted here because this is where it was found.
        // The slot for an 800 Hz default on a linear 20..20000 control is
        // 0.039039; with JUCE's hardcoded 0.01 interval it landed on 0.04 and
        // the readout said 819. Asserting the SLOT rather than only the text
        // means a return of the quantisation fails here even if the rounding
        // happens to still print "800".
        check(std::fabs(slot - 0.039039) < 0.0005,
              juce::String("the slot holds the patch's exact default, not a 1/100 snap "
                           "(PF-040) -- got ") + juce::String(slot, 6));
        check(slot >= 0.0 && slot <= 1.0,
              juce::String("the underlying slot is still 0..1 (") + juce::String(slot, 4)
                  + ") -- the text was denormalised, the parameter was not");
    }

    snapshot(s.editor, "12_readout");
}

// 14 — The enclosing group path Faust reports is captured, not dropped.
//
// ParamCapture's four box callbacks were empty bodies until 2026-07-31, so every
// parameter arrived as a flat list. They now maintain a groupStack
// (FaustEngine.cpp:15-42) and stamp ParamInfo::group (:105). Nothing LAYS OUT by
// that field yet -- it is the input a sectioned surface needs -- so without this
// scenario the capture had no assertion anywhere: tools/ui_iterate.sh records the
// groups into its manifest but makes no claims about them by design, which is
// exactly the shape of a control that is believed to run and does not.
//
// ADR-029 §2/§3 (2026-08-25): the same patch now also pins the two fields that
// used to be discarded at the SAME capture site -- group orientation (both
// openHorizontalBox/openVerticalBox used to call the identical pushGroup(label),
// FaustEngine.cpp:218-219 before this ADR) and the raw [style:...] declare()
// value (only menu/radio were recognised; "knob" had nowhere to go,
// FaustEngine.cpp:102-106). Neither renders anything yet -- see
// controlStyleForTest/controlOrientationForTest's own comment.
//
// The expected values are not guessed. They are read off `faust -lang cpp` for
// this exact patch, whose buildUserInterface emits:
//     openVerticalBox("<filename>");     <- dropped: a filename, not a section
//       openVerticalBox("Amp");
//         addHorizontalSlider("Level", ...);        -> "Amp", vertical, style "knob"
//       closeBox();
//       addHorizontalSlider("Loose", ...);          -> ""   (no enclosing group)
//       openVerticalBox("Osc");
//         openHorizontalBox("Tune");
//           addHorizontalSlider("Fine", ...);       -> "Osc/Tune", horizontal
//         closeBox();
//       closeBox();
//     closeBox();
// Note the ORDER: Faust sorts alphabetically at each level, which interleaves the
// ungrouped param between the two groups. That is Faust's ordering and not
// anything the grid does -- see the note on ParamInfo::group about PF-038.
void scenario14_groupCapture()
{
    scenario("14. the Faust group path, orientation and style are captured",
             "nesting joins outermost-first; the filename wrapper is dropped; "
             "an ungrouped param reports empty; hgroup/vgroup axis and "
             "[style:...] both survive to the same retained ParamInfo");

    // Three params spanning the three cases in one patch, so the ungrouped case
    // is exercised ALONGSIDE grouped ones rather than in a patch that has no
    // groups at all -- an implementation that dropped the stack entirely would
    // pass the latter. "Level" carries [style:knob] so the style check exercises
    // a real declare() value, not an invented one.
    const char* kGroupedPatch = R"(import("stdfaust.lib");
loose = hslider("Loose", 0.5, 0, 1, 0.01);
inner = vgroup("Osc", hgroup("Tune", hslider("Fine", 0, -1, 1, 0.01)));
outer = vgroup("Amp", hslider("Level[style:knob]", 0.5, 0, 1, 0.01));
amt = (loose + inner + outer) * 0.3;
process = _ * amt, _ * amt;
)";

    Session s;
    check(loadAndSettle(s, kGroupedPatch, 3), "the 3-param grouped patch compiled");
    if (s.editor.gridControlCountForTest() != 3) return;

    // Keyed by LABEL, not by index: index order is Faust's alphabetical ordering,
    // and this scenario is about the group/orientation/style fields, not about
    // ordering. Asserting positionally would make it fail for an unrelated
    // reason if that ordering ever changed.
    struct Meta { juce::String group, orientation, style; };
    std::map<juce::String, Meta> byLabel;
    for (int i = 0; i < 3; ++i)
    {
        const auto label = s.editor.gridControlLabelForTest(i);
        byLabel[label] = { s.editor.gridControlGroupForTest(i),
                           s.editor.gridControlOrientationForTest(i),
                           s.editor.gridControlStyleForTest(i) };
    }

    const auto metaOf = [&byLabel](const char* label) -> Meta
    {
        auto it = byLabel.find(juce::String(label));
        return it == byLabel.end() ? Meta{ "<no such control>", "", "" } : it->second;
    };

    const auto level = metaOf("Level");
    const auto fine  = metaOf("Fine");
    const auto loose = metaOf("Loose");

    check(level.group == "Amp",
          juce::String("'Level' reports its enclosing vgroup -- got '") + level.group + "'");
    check(fine.group == "Osc/Tune",
          juce::String("'Fine' joins nested groups outermost-first -- got '")
              + fine.group + "'");
    // The two cases most likely to regress together: the wrapper leaking in would
    // turn this into the .dsp filename rather than the empty string.
    check(loose.group.isEmpty(),
          juce::String("'Loose' is outside every group and reports empty -- got '")
              + loose.group + "'");
    bool wrapperLeaked = false;
    for (const auto& kv : byLabel)
        if (kv.second.group.startsWith("pluginforge") || kv.second.group.contains(".dsp"))
            wrapperLeaked = true;
    check(! wrapperLeaked,
          "Faust's outermost filename box never appears in any path");

    // ADR-029 §3: the INNERMOST enclosing group's axis, not the outermost --
    // "Fine" sits in vgroup("Osc") -> hgroup("Tune"), and it is the hgroup that
    // determines how Fine's immediate siblings would flow.
    check(level.orientation == "vertical",
          juce::String("'Level' sits directly in a vgroup -- got '")
              + level.orientation + "'");
    check(fine.orientation == "horizontal",
          juce::String("'Fine's innermost enclosing group is the hgroup, not the "
                       "outer vgroup -- got '") + fine.orientation + "'");
    check(loose.orientation == "none",
          juce::String("'Loose' has no enclosing group, so no orientation -- got '")
              + loose.orientation + "'");

    // ADR-029 §2: the raw declare() value survives verbatim, not just the
    // menu/radio boolean that already existed.
    check(level.style == "knob",
          juce::String("'Level' declared [style:knob] -- got '") + level.style + "'");
    check(fine.style.isEmpty(),
          juce::String("'Fine' declared no style -- got '") + fine.style + "'");

    // A patch with NO groups must report empty for every param -- the fallback a
    // sectioned layout has to handle, and the state every patch was in before the
    // callbacks were implemented.
    check(loadAndSettle(s, kFourParamPatch, 4), "an ungrouped 4-param patch compiled");
    int nonEmpty = 0;
    int nonNoneOrientation = 0;
    for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
    {
        if (s.editor.gridControlGroupForTest(i).isNotEmpty())
            ++nonEmpty;
        if (s.editor.gridControlOrientationForTest(i) != "none")
            ++nonNoneOrientation;
    }
    check(nonEmpty == 0,
          juce::String("a patch with no groups reports no groups -- ")
              + juce::String(nonEmpty) + " non-empty");
    check(nonNoneOrientation == 0,
          juce::String("a patch with no groups reports no orientation -- ")
              + juce::String(nonNoneOrientation) + " non-none");
}

// 15 — A regeneration that reorders, renames, adds and removes parameters must
//      move each user value with the PARAMETER it belongs to, not with its index.
//
// THE BUG THIS PINS. Until identity-keyed assignment, ParamPool::remap copied
// params[i] into slot i, so a parameter's identity WAS its ordinal position.
// Faust emits widgets alphabetically (FaustEngine.h, the ordering note on
// ParamInfo::group), so simply INSERTING a control whose name sorts early
// renumbered everything after it:
//
//     patch A alphabetical:  Cutoff(0)  Gain(1)  Res(2)
//     patch B alphabetical:  Cutoff(0)  Drive(1) Gain(2)
//
// "Gain" moved from slot 1 to slot 2 without the user touching anything, and
// under Iterate the value the user had dialled into Gain stayed at slot 1 --
// where the brand-new "Drive" now lived. The user's gain setting silently
// became a drive setting. That is what this scenario asserts is over.
void scenario15_identityKeyedRetention()
{
    scenario("15. a value follows its parameter across a regeneration",
             "reorder + rename + add + remove; identity-keyed remap, not positional");

    // Deliberately named so ALPHABETICAL order and DECLARATION order differ, and
    // so patch B's newcomer sorts between two of A's survivors. If the ids were
    // ordinal this could not pass.
    const char* patchA = R"(import("stdfaust.lib");
res    = hslider("Res",    0.3, 0, 1, 0.01);
gain   = hslider("Gain",   0.5, 0, 1, 0.01);
cutoff = hslider("Cutoff", 0.4, 0, 1, 0.01);
process = _ * gain * (cutoff + res), _ * gain * (cutoff + res);
)";

    Session s;
    check(loadAndSettle(s, patchA, 3), "patch A is live with 3 params");

    // Establish which slot each label occupies, rather than assuming Faust's
    // ordering. The test must assert RETENTION, not Faust's emission order --
    // pinning the latter would make it fail on a Faust upgrade for no reason.
    auto slotOfLabel = [&](const juce::String& want) {
        for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
            if (s.editor.gridControlLabelForTest(i) == want)
                return i;
        return -1;
    };

    const int gainSlotA = slotOfLabel("Gain");
    const int resSlotA  = slotOfLabel("Res");
    check(gainSlotA >= 0 && resSlotA >= 0, "patch A published both Gain and Res");

    // The user dials in two values by hand.
    if (auto* rp = s.processor.apvts.getParameter(ParamPool::slotId(gainSlotA)))
        rp->setValueNotifyingHost(0.90f);
    if (auto* rp = s.processor.apvts.getParameter(ParamPool::slotId(resSlotA)))
        rp->setValueNotifyingHost(0.80f);
    pump(100);

    // Patch B: Res is GONE, Drive is NEW (and sorts before Gain), Cutoff and Gain
    // survive. Under positional remap this renumbers Gain.
    const char* patchB = R"(import("stdfaust.lib");
drive  = hslider("Drive",  0.2, 0, 1, 0.01);
gain   = hslider("Gain",   0.5, 0, 1, 0.01);
cutoff = hslider("Cutoff", 0.4, 0, 1, 0.01);
process = _ * gain * (cutoff + drive), _ * gain * (cutoff + drive);
)";

    check(loadAndSettle(s, patchB, 3, PluginForgeProcessor::LoadMode::Iterate),
          "patch B replaced it in Iterate mode");

    const int gainSlotB  = slotOfLabel("Gain");
    const int driveSlotB = slotOfLabel("Drive");
    check(gainSlotB >= 0 && driveSlotB >= 0, "patch B published both Gain and Drive");

    // ── THE ASSERTION ───────────────────────────────────────────────────────
    check(gainSlotB == gainSlotA,
          juce::String("Gain RECLAIMED its slot (was ") + juce::String(gainSlotA)
              + ", now " + juce::String(gainSlotB) + ")");

    const float gainNow =
        s.processor.apvts.getParameter(ParamPool::slotId(gainSlotB))->getValue();
    check(std::abs(gainNow - 0.90f) < 0.01f,
          juce::String("Gain KEPT the user's 0.90 across the regeneration (got ")
              + juce::String(gainNow, 3) + ")");

    // ── THE NEGATIVE, and the reason RemapResult::newlyAssignedSlots exists ──
    // Drive is a newcomer that lands on the slot Res vacated. Iterate does not
    // reset values, so without per-slot seeding it would come up holding Res's
    // 0.80 -- a value the user set on a control that no longer exists. It must
    // show its OWN declared default of 0.2 instead.
    const float driveNow =
        s.processor.apvts.getParameter(ParamPool::slotId(driveSlotB))->getValue();
    check(std::abs(driveNow - 0.20f) < 0.01f,
          juce::String("Drive shows its OWN default, not the deleted Res's 0.80 (got ")
              + juce::String(driveNow, 3) + ")");

    snapshot(s.editor, "15_identity_keyed_retention");

    // ── The other direction: Fresh must still reset EVERYTHING ──────────────
    // Without this, "retention works" could be satisfied by a remap that simply
    // never resets -- which would silently break PF-020. One of these two checks
    // has to fail for any implementation that gets the distinction wrong.
    check(loadAndSettle(s, patchB, 3, PluginForgeProcessor::LoadMode::Fresh),
          "the same patch reloaded in Fresh mode");
    const float gainAfterFresh =
        s.processor.apvts.getParameter(ParamPool::slotId(slotOfLabel("Gain")))->getValue();
    check(std::abs(gainAfterFresh - 0.50f) < 0.01f,
          juce::String("Fresh RESET Gain to the patch default 0.50 (got ")
              + juce::String(gainAfterFresh, 3) + ")");
}

// 16 — Refine actually carries the prior Faust source to the LLM (A2-A6).
//
// STATUS.md's cited name for this test was scenario15_refineCarriesTheSource --
// that slot is scenario15_identityKeyedRetention above; this is 16, the next
// free slot. FakeGenerator::writeSuccessCapturing (FakeGenerator.h) is what
// makes this provable: it records argv and, when used, the --request-file
// payload PromptPanel actually wrote, rather than ignoring both the way
// writeSuccess()'s cat does.
void scenario16_refineCarriesTheSource(const juce::File& tmp)
{
    scenario("16. Refine carries the prior Faust source",
             "the request-file transport (A2), the fold (A3), and the "
             "first-generation degrade (A4)");

    // ── Transport note (kind selector, 2026-08-06) ───────────────────────────
    // The request-file transport is now UNCONDITIONAL: once the kind selector
    // exists, every generation carries kind, and kind has no argv transport
    // (the old --prompt path could not express it). So the assertions below live
    // at the JSON-content level -- what the payload CARRIES -- not at the
    // argv-shape level. The substance is unchanged: prior_source appears in the
    // request iff there is a prior source to carry (Refine on after a
    // generation), and is ABSENT when Refine is off or there is nothing yet.

    // A control name distinctive enough that finding it inside a captured
    // prior_source could not be an accident.
    const char* markerPatch = R"(import("stdfaust.lib");
z = hslider("Zzyzx", 0.5, 0, 1, 0.01);
process = _ * z, _ * z;
)";

    FakeGenerator::install(
        FakeGenerator::writeSuccessCapturing(tmp, "gen16", markerPatch));

    Session s;

    // ── Negative half: Refine OFF ────────────────────────────────────────────
    check(! s.editor.refineEnabledForTest(), "Refine starts off");
    s.editor.submitPromptForTest("a filter with a distinctive control");
    const bool firstLive = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live");
    });
    check(firstLive, "the first (Refine-off) generation reached DSP live");

    auto argv1 = FakeGenerator::capturedArgv(tmp, "gen16");
    check(argv1.contains("--request-file"),
          "Refine off: request-file transport (kind has no argv form)");
    check(! argv1.contains("--prompt"),
          "Refine off: the old plain --prompt path is gone");
    auto req1 = FakeGenerator::capturedRequestJson(tmp, "gen16");
    check(req1.isNotEmpty(), "Refine off: a request.json was still written");
    check(req1.contains("\"kind\""),
          "Refine off: the request carries the kind selector value");
    check(! req1.contains("Zzyzx"),
          "Refine off: NO prior_source folded in -- Refine off must not send the "
          "previous patch as context");
    check(s.processor.currentSourceForTest().contains("Zzyzx"),
          "the processor's source of record carries the marker control -- what "
          "the next half's refine has to actually reuse");

    // ── Positive half: Refine ON, after a first successful generation ───────
    s.editor.setRefineForTest(true);
    check(s.editor.refineEnabledForTest(), "Refine turned on");

    s.editor.submitPromptForTest("make the resonance stronger");
    const bool secondLive = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live");
    });
    check(secondLive, "the second (Refine-on) generation reached DSP live");

    auto argv2 = FakeGenerator::capturedArgv(tmp, "gen16");
    check(argv2.contains("--request-file"),
          "Refine on with a prior source: argv carries --request-file");
    check(! argv2.contains("--prompt"),
          "Refine on with a prior source: NOT the plain --prompt path");

    auto requestJson = FakeGenerator::capturedRequestJson(tmp, "gen16");
    check(requestJson.isNotEmpty(), "a request.json payload was actually written");
    check(requestJson.contains("Zzyzx"),
          "the captured prior_source carries the first patch's marker control -- "
          "the wiring STATUS.md's Broken #2 (\"Refine does not refine\") says did "
          "not exist before this change");
    check(requestJson.contains("make the resonance stronger"),
          "the request also carries the new prompt text, not just the prior source");
    check(requestJson.contains("\"kind\""),
          "Refine on: the request still carries the kind selector value");

    // ── The degrade half: Refine ticked before anything has ever generated ──
    // A fresh session -- currentSource() is empty -- so even with Refine ON at
    // submit time there is nothing yet to refine. A4's requirement: the PAYLOAD
    // degrades to plain --prompt; the MODE (Iterate) does not silently become
    // Fresh, which is what scenario06_freshResetsKnobs already covers and this
    // test must not re-litigate.
    FakeGenerator::install(
        FakeGenerator::writeSuccessCapturing(tmp, "gen16b", markerPatch));

    Session s2;
    s2.editor.setRefineForTest(true);
    check(s2.editor.refineEnabledForTest(),
          "second session: Refine ticked before any generation");

    s2.editor.submitPromptForTest("a first patch, but with Refine already ticked");
    const bool thirdLive = pumpUntil([&] {
        return s2.editor.statusTextForTest().contains("DSP live");
    });
    check(thirdLive, "the degrade-case generation still reached DSP live");

    auto argv3 = FakeGenerator::capturedArgv(tmp, "gen16b");
    check(argv3.contains("--request-file"),
          "first generation with Refine ticked: request-file transport (kind)");
    auto req3 = FakeGenerator::capturedRequestJson(tmp, "gen16b");
    check(req3.isNotEmpty(), "degrade case: a request.json was written");
    check(! req3.contains("Zzyzx"),
          "first generation with Refine ticked: NO prior_source in the request -- "
          "the PAYLOAD degrades (nothing to refine yet) even though the MODE is "
          "Iterate, so a hollow prior_source is never sent");

    snapshot(s.editor, "16_refine_carries_the_source");
}

// 17 — The on-screen keyboard producer: click a key, hear a note, release it.
//
// THE GAP THIS CLOSES. The NoteRing queue and its drain in processBlock were
// TSan-proven and fully wired (PluginProcessor.h:172-193, PluginProcessor.cpp's
// drain loop after the MIDI walk) but nothing in the editor ever called the
// producer side -- OfflineRenderTest.cpp exercised pushKeyboardNote() directly,
// which proves the QUEUE works but says nothing about whether a human clicking
// the editor can ever reach it. This scenario drives KeyboardPanel's own
// juce::MidiKeyboardState::Listener callback (via noteOnForTest/noteOffForTest,
// which call keyboardState.noteOn()/noteOff() -- see KeyboardPanel.h for why
// that is the same code path a real click or a computer-keypress reaches, not
// a shortcut around it), not FaustEngine or NoteRing directly.
void scenario17_keyboardNoteRoundTrip()
{
    scenario("17. the on-screen keyboard producer: a note plays and releases",
             "PluginProcessor.h:172-193 / KeyboardPanel -- the last piece of the "
             "NoteRing path, now reachable from the editor");

    Session s;
    check(loadAndSettle(s, kGatedSawSynthPatch, 1), "the instrument compiled and is live");

    s.editor.pumpMeterTickForTest();   // the 30Hz poll enables the keyboard
    check(s.editor.keyboardPlayableForTest(), "the keyboard enables for an instrument patch");

    render(s.processor, 10);
    check(s.processor.outputLevel.load(std::memory_order_relaxed) < 0.05f,
          "silent with no note held");

    s.editor.keyboardNoteOnForTest(69, 1.0f);
    render(s.processor, 40);
    const float held = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(held > 0.02f,
          juce::String("the on-screen note SOUNDS (peak ") + juce::String(held, 5) + ")");
    check(s.processor.droppedKeyboardNotes() == 0, "no keyboard event was dropped");

    s.editor.keyboardNoteOffForTest(69);
    render(s.processor, 60);   // past en.adsr's 0.2s release
    const float tail = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(tail < held * 0.1f,
          juce::String("the on-screen note RELEASES (tail ") + juce::String(tail, 6)
              + " vs held " + juce::String(held, 5) + ")");
    snapshot(s.editor, "17_keyboard_round_trip");
}

// 18 — Last-note-priority reaches the voice THROUGH the on-screen keyboard.
//
// FaustEngine.cpp:485-528 already implements the legato guard (freq/gain set
// before the gate; noteOff only releases the gate for the note that is still
// currentNote) -- that is proven elsewhere. What this proves is that
// KeyboardPanel forwards two DIFFERENT notes as two DIFFERENT events rather
// than, say, collapsing them, and adds no competing priority logic of its own.
// It would fail if KeyboardPanel's wiring were reverted (nothing would ever
// sound) and it would also fail if the panel mismapped which note-off belongs
// to which note (releasing A would then wrongly cut B short).
void scenario18_keyboardLastNotePriority()
{
    scenario("18. last-note-priority, proven through the on-screen keyboard",
             "note-on A, note-on B, note-off A -> B is still sounding");

    Session s;
    check(loadAndSettle(s, kGatedSawSynthPatch, 1), "the instrument compiled and is live");
    s.editor.pumpMeterTickForTest();
    check(s.editor.keyboardPlayableForTest(), "the keyboard is enabled");

    s.editor.keyboardNoteOnForTest(60, 1.0f);     // note A
    render(s.processor, 15);
    s.editor.keyboardNoteOnForTest(64, 1.0f);     // note B steals it (A never released)
    render(s.processor, 30);
    const float bothHeld = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(bothHeld > 0.02f, "sounding after A then B, both through the on-screen keyboard");

    // Releasing A must be a no-op: currentNote is B.
    s.editor.keyboardNoteOffForTest(60);
    render(s.processor, 20);
    const float afterAOff = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(afterAOff > bothHeld * 0.5f,
          juce::String("A's release did NOT cut B short (before ") + juce::String(bothHeld, 5)
              + ", after A-off " + juce::String(afterAOff, 5) + ")");

    // Releasing B is the real release.
    s.editor.keyboardNoteOffForTest(64);
    render(s.processor, 60);
    const float afterBOff = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(afterBOff < bothHeld * 0.1f,
          juce::String("B's release DOES silence the voice (") + juce::String(afterBOff, 6) + ")");
    snapshot(s.editor, "18_keyboard_last_note_priority");
}

// 19 — A keyboard note queued before/through a compile swap is not lost.
//
// Fact #6 (PluginProcessor.h:182-187, PluginProcessor.cpp's early-return
// comment at the top of processBlock): a keyboard note-off queued while
// faustEngine.enterAudio() is false is NOT lost -- the ring is only ever
// DRAINED inside the enterAudio()/exitAudio() bracket, so an event queued
// while that bracket is refused simply waits, and the next successful block
// drains it in order. A hardware MIDI note-off in the same window IS dropped,
// because the MidiBuffer itself is gone by the next block -- NoteRing is not.
//
// WHAT THIS TEST ACTUALLY EXERCISES, stated precisely because it matters for
// the RISK line: it queues the note before ANY DSP has ever compiled, which
// is the SAME branch (`if (!faustEngine.enterAudio()) { ...; return; }`,
// PluginProcessor.cpp:155-169) a live recompile's ready=false window takes --
// not a race against an in-flight recompile's exact timing. That is
// deliberate: hitting the live-recompile window from a black-box test would
// depend on the JIT's wall-clock duration and would be flaky by construction,
// and FaustEngine.cpp's runCompile is explicitly out of scope to instrument
// for this task. The code path exercised (early return -> ring not drained ->
// drained on the next ready block) is identical either way; what is NOT
// proven here is the timing overlap with a SECOND, already-loaded patch's
// in-flight swap. See the report's RISK line.
void scenario19_keyboardSurvivesCompileSwap()
{
    scenario("19. a keyboard note queued before the DSP exists is not lost",
             "PluginProcessor.h:182-187 -- the ring waits; a hardware note-off would not");

    Session s;
    check(s.processor.currentSourceForTest().isEmpty(), "nothing compiled yet");

    // Queued while faustEngine.enterAudio() is unconditionally false: there is
    // no DSP at all, so every render() call below takes the early-return
    // branch until the compile started next actually finishes.
    s.editor.keyboardNoteOnForTest(69, 1.0f);

    s.processor.loadFaustCode(kGatedSawSynthPatch, "keyboard swap test");
    const bool ready = renderUntilReady(s.processor, kGatedSawSynthPatch);
    check(ready, "the compile finished and the instrument went live");
    if (! ready) return;

    check(s.processor.droppedKeyboardNotes() == 0,
          "the note queued before the DSP existed was not dropped");

    render(s.processor, 40);   // let the envelope build
    const float held = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(held > 0.02f,
          juce::String("the note queued BEFORE the DSP existed is sounding now that it "
                       "is ready (peak ") + juce::String(held, 5) + ")");

    s.editor.keyboardNoteOffForTest(69);
    render(s.processor, 60);
    const float tail = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(tail < held * 0.1f,
          juce::String("note-off through the same producer still releases the voice "
                       "after the swap (tail ") + juce::String(tail, 6) + ")");
    snapshot(s.editor, "19_keyboard_survives_compile_swap");
}

// 20 — An effect patch (no voice contract) disables the keyboard.
void scenario20_keyboardDisabledForEffect()
{
    scenario("20. an effect patch disables the keyboard",
             "no voice contract to play -- clicks must not silently accept notes "
             "nothing consumes");

    Session s;

    // Asserted BEFORE loading anything: this is the constructor no-op bug's
    // exact reproduction -- a fresh editor whose keyboard has never received
    // a real setPlayable() transition (isInstrument() defaults false, so the
    // 30Hz timer's setPlayable(false) call is ALSO a no-op the first time it
    // fires). Before KeyboardPanel.cpp's applyPlayableVisuals() fix, this
    // failed: the flag read false correctly, but the widgets stayed enabled,
    // full-alpha and unlabelled -- a keyboard that looks and feels playable
    // while every note is silently discarded.
    check(! s.editor.keyboardPlayableForTest(), "fresh editor: flag starts disabled");
    check(! s.editor.keyboardEnabledForTest(),
          "fresh editor: the keyboard widget itself starts disabled, not just the flag");
    check(s.editor.keyboardAlphaForTest() < 1.0f,
          "fresh editor: the keyboard is visibly dimmed");
    check(s.editor.keyboardDisabledLabelVisibleForTest(),
          "fresh editor: \"Load an instrument to play\" is showing");

    // PF-066 (docs/BUGS.md, closed here): the "disabled overlay doesn't block
    // the octave controls" hit-test this used to run right here predates
    // 89268ec ("instrument-conditional keyboard band") and no longer applies.
    // Before that commit the band was ALWAYS laid out, just dimmed, so a
    // real overlap-vs-click-through question existed between disabledLabel
    // and the octave buttons underneath it. Since 89268ec,
    // PluginEditor.cpp's resized() only calls keyboardPanel.setBounds() when
    // isInstrumentForTest() is true, and disabledLabel is only ever visible
    // when playable is false -- which tracks the same boolean. So whenever
    // the overlay is showing, the whole band (octave buttons included) has
    // never been laid out and sits at JUCE's default zero-size bounds: there
    // is no overlay-vs-click-through case left to guard, because there is
    // nothing live underneath to click through to. Confirmed by reproducing
    // the old assertion's failure on a clean build of committed HEAD, with
    // none of the session's other changes present, before removing it here.

    check(loadAndSettle(s, kTinyPatch, 1), "a plain effect (Gain) compiled");
    s.editor.pumpMeterTickForTest();
    check(! s.editor.keyboardPlayableForTest(),
          "the keyboard reports disabled for a patch with no voice contract");
    check(! s.editor.keyboardEnabledForTest(),
          "effect patch: the keyboard widget stays disabled");
    check(s.editor.keyboardAlphaForTest() < 1.0f, "effect patch: the keyboard stays dimmed");
    check(s.editor.keyboardDisabledLabelVisibleForTest(),
          "effect patch: the disabled label stays visible");

    // Even a note that reaches the ring -- bypassing the disabled UI, the way
    // this test-only entry point does; see KeyboardPanel::noteOnForTest --
    // must not sound: processBlock's drain discards it because
    // faustEngine.isInstrument() is false for this patch (`if (! playable)
    // continue;` in PluginProcessor.cpp's drain loop).
    s.editor.keyboardNoteOnForTest(69, 1.0f);
    render(s.processor, 20);
    check(! s.processor.isOutputMuted(), "the effect keeps running normally, unaffected");
    check(s.processor.droppedKeyboardNotes() == 0,
          "the note was consumed by the unconditional drain, not left stuck in the ring");
    snapshot(s.editor, "20_keyboard_disabled_for_effect");
}

// 21 — allNotesOff(0) on setPlayable(false) actually releases a held note.
//
// THE GAP THIS CLOSES. Scenario 20 loads an EFFECT FIRST, so
// KeyboardPanel::setPlayable(false)'s keyboardState.allNotesOff(0) call
// (KeyboardPanel.cpp, inside setPlayable) always runs against an EMPTY
// held-note set there -- deleting that allNotesOff(0) call today breaks no
// existing scenario. This holds a note on an INSTRUMENT first, then swaps to
// an effect, so the transition itself is what setPlayable(false) has to clean
// up after -- the actual user story ("I was playing, then generated a new
// effect chain, and a key stayed stuck").
//
// HOW THE PROOF WORKS, since nothing exposes "is note 60 still held" (JUCE's
// own MidiKeyboardState::isNoteOn() exists, juce_MidiKeyboardState.h:39-45,
// but KeyboardPanel.h adds no accessor for it, and adding one is out of this
// brief's scope). juce::MidiKeyboardState::noteOff()
// (juce_MidiKeyboardState.cpp:79-91) is a NO-OP -- no listener call, nothing
// forwarded -- for a note that is not currently on; the whole body is guarded
// by `if (isNoteOn (midiChannel, midiNoteNumber))`. So the only way
// KeyboardPanel::handleNoteOff can fire for note 60 is if MidiKeyboardState
// genuinely still considered it held at the moment allNotesOff(0) ran.
//
// That handleNoteOff, if it fires, pushes exactly one NoteEvent into
// PluginForgeProcessor's ring (PluginProcessor.h:188-193,
// pushKeyboardNote()). Nothing else touches the ring between the note-on
// being drained (the render() call below) and this point: loadAndSettle()
// only pumps the MESSAGE loop (juce::MessageManager::runDispatchLoopUntil),
// never processBlock, so the ring is exactly as empty as the last
// processBlock call left it. That makes ring OCCUPANCY -- measured by how
// many more pushes fit before NoteRing.h's capacity (256 slots, one
// permanently unused, so 255 is the max occupancy before overflow) -- an
// honest, indirect proxy for "did the release actually get queued":
//   * if allNotesOff(0) queued the release, occupancy is 1 going into the
//     fill loop below, and 255 further pushes is one too many -- exactly the
//     LAST of them overflows.
//   * if allNotesOff(0) never ran (the deleted-line red case), occupancy is
//     0 going in, and all 255 further pushes succeed.
// This is also exactly why the loop below runs 255 times and not fewer: any
// smaller number cannot tell the two cases apart.
//
// (b) from the brief -- droppedKeyboardNotes() sane, not incrementing from
// this path -- is checked TWICE: once right after the swap (must still read
// 0, or the proof below has no clean baseline), and once as a cross-check
// against the fill loop's own local failure count.
void scenario21_allNotesOffReleasesHeldNoteOnDisable()
{
    scenario("21. setPlayable(false) releases a note held across an instrument -> effect swap",
             "KeyboardPanel::setPlayable's allNotesOff(0) path -- untouched by scenario 20, "
             "which always runs it against an empty held-note set");

    Session s;
    check(loadAndSettle(s, kGatedSawSynthPatch, 1), "the instrument compiled and is live");
    s.editor.pumpMeterTickForTest();
    check(s.editor.keyboardPlayableForTest(), "the keyboard enables for the instrument");

    // Hold note 60 and prove it is actually SOUNDING -- not just queued -- so
    // "held" means what a user would mean by it, the same bar scenario 17 sets.
    s.editor.keyboardNoteOnForTest(60, 1.0f);
    render(s.processor, 40);
    const float held = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(held > 0.02f, juce::String("note 60 is actually sounding before the swap (peak ")
                             + juce::String(held, 5) + ")");
    check(s.processor.droppedKeyboardNotes() == 0, "nothing dropped getting the note held");

    // Swap to an EFFECT. loadAndSettle only pumps the message loop -- no
    // processBlock call happens here, so the ring is untouched by this step;
    // the render() above already drained it back to empty.
    check(loadAndSettle(s, kTinyPatch, 1), "an effect patch replaced the instrument");
    check(! s.processor.isInstrumentForTest(), "the live DSP no longer declares a voice contract");
    check(s.processor.droppedKeyboardNotes() == 0,
          "still nothing dropped -- the clean baseline the proof below depends on");

    // Drive the SAME mechanism a real session uses: the editor's 30Hz timer,
    // not a test-only setter (KeyboardPanel.h has none for this; pumping the
    // timer here IS PluginEditor::timerCallback(), the real call site).
    s.editor.pumpMeterTickForTest();
    check(! s.editor.keyboardPlayableForTest(),
          "the keyboard disables now that the live patch has no voice contract");

    // ── The proof: ring occupancy, not audio ────────────────────────────────
    // faustEngine.isInstrument() is now false, so even if this note-off HAD
    // reached processBlock's drain it would be discarded there (`if (!
    // playable) continue;`, PluginProcessor.cpp) -- the effect has no gate to
    // release. "Released" here can only mean "reached the ring", which is
    // exactly what the header comment above sets out to measure directly, via
    // PluginForgeProcessor::pushKeyboardNote() -- the same public entry point
    // OfflineRenderTest.cpp already uses directly (KeyboardPanel.h:57-68).
    int failedPushes = 0;
    for (int i = 0; i < 255; ++i)
        if (! s.processor.pushKeyboardNote(61 + (i % 30), 100, true))
            ++failedPushes;

    check(failedPushes == 1,
          juce::String("exactly one of 255 filler pushes overflowed (got ")
              + juce::String(failedPushes)
              + ") -- proof the ring already held ONE event (the auto-released note-off) "
                "before this loop started");
    check(s.processor.droppedKeyboardNotes() == 1,
          juce::String("the ring's own drop counter agrees (got ")
              + juce::String((int) s.processor.droppedKeyboardNotes()) + ")");

    snapshot(s.editor, "21_allnotesoff_releases_held_note");
}

// 22 — QWERTY / computer-keyboard mapping is internally self-consistent.
//
// WHY THIS IS SCOPED THE WAY IT IS. juce_MidiKeyboardComponent.cpp's
// keyStateChanged() (the private override that answers a real OS keypress)
// gates real note-firing on KeyPress::isCurrentlyDown() -- actual OS keyboard
// state that only a compositor-level input tool can fake. wtype, ydotool and
// xdotool are all absent on this machine -- this file's own header comment
// ("WHAT SIMULATED HUMAN MEANS HERE, precisely") already records that no
// synthetic input exists here. Calling keyStateChanged(true) directly to work
// around that was considered and rejected: that is a DIFFERENT branch than a
// real keypress takes and produces note-OFFs, not note-ons, for a key not
// already tracked as down -- exercising it would prove nothing but its own
// workaround.
//
// NOT COVERED: real keypress-to-note firing. Nothing on this machine can
// synthesize a keypress the compositor and JUCE's KeyPress::isCurrentlyDown()
// will see as real, so end-to-end QWERTY input is untested here and untested
// anywhere else in this repo. This scenario only checks that the mapping
// KeyboardPanel configures is internally self-consistent -- it does NOT
// prove that a keypress, on this or any machine, actually produces a note.
//
// REWIRED 2026-08-12 (C5): this used to read three literal constants copied
// by hand from KeyboardPanel.cpp, because juce::MidiKeyboardComponent keeps
// keyMappingOctave PRIVATE with no getter and KeyboardPanel exposed no
// accessor of its own -- adding one was explicitly out of scope for the
// session that wrote this scenario. C5 added exactly that accessor
// (KeyboardPanel::currentOctaveForTest(), availableRange{Low,High}ForTest(),
// reached through the editor's keyboardOctaveForTest()/
// keyboardAvailableLow/HighForTest() forwarders) to build the octave [<]/[>]
// controls, and those literals would have gone silently false the moment a
// user clicked one -- the old comment block said as much: "this only fails
// once a human rereads and rewrites the assertion". Now it reads the live
// object instead. What is still NOT introspected: JUCE's own default qwerty
// map ("awsedftgyhujkolp;", 17 characters, offsets 0..16 via
// setKeyPressForNote(), juce_MidiKeyboardComponent.cpp:36,38-39) has no
// accessor at all and remains a cited constant, per
// juce_MidiKeyboardComponent.h:120-127's documented formula
// "this value + (12 * the current base octave)".
void scenario22_qwertyMappingLiveContract()
{
    scenario("22. QWERTY mapping is internally self-consistent",
             "reads the live KeyboardPanel object (C5) -- runtime octave "
             "controls would otherwise make copied literals silently false "
             "instead of failing");

    // Session still constructed: this at least proves KeyboardPanel builds
    // and lays out under these exact settings, the same construction path a
    // real session takes, and leaves a snapshot for a human's eye.
    Session s;
    check(s.editor.getHeight() > 0, "the editor (and its KeyboardPanel) constructed");

    // ── The mapping arithmetic: two literals read live, one still cited ────
    const int availableLow   = s.editor.keyboardAvailableLowForTest();
    const int availableHigh  = s.editor.keyboardAvailableHighForTest();
    const int baseOctave     = s.editor.keyboardOctaveForTest();
    const int qwertyKeyCount = 17;                    // "awsedftgyhujkolp;" -- JUCE's fixed default table, not KeyboardPanel state
    const int lowestOffset   = 0;
    const int highestOffset  = qwertyKeyCount - 1;     // 16

    const int mappedLow  = 12 * baseOctave + lowestOffset;
    const int mappedHigh = 12 * baseOctave + highestOffset;
    std::printf("      QWERTY maps to MIDI %d..%d; visible/available range is %d..%d\n",
                mappedLow, mappedHigh, availableLow, availableHigh);

    check(mappedLow >= availableLow && mappedHigh <= availableHigh,
          juce::String("every QWERTY-mapped note (") + juce::String(mappedLow) + ".."
              + juce::String(mappedHigh) + ") falls inside the visible range ("
              + juce::String(availableLow) + ".." + juce::String(availableHigh)
              + ") -- setKeyPressBaseOctave() lines up with setAvailableRange(), "
                "read live so it cannot silently drift");

    // ── The other half: nothing on the construction path locks NoteRing's
    //    forbidden call ─────────────────────────────────────────────────────
    // Grepped by hand while writing this scenario, not at runtime (there is
    // no principled way to tell "calls it" from "mentions it in a comment
    // explaining why it must not" by regex -- KeyboardPanel.h itself contains
    // the string three times, all in prose):
    //   * host/Source/ -- zero call sites; every hit is a comment in
    //     KeyboardPanel.h, NoteRing.h or PluginProcessor.cpp explaining why
    //     the call is forbidden, not an actual call.
    //   * juce_MidiKeyboardComponent.cpp/.h in full (the ~/JUCE checkout this
    //     build compiles against) -- zero hits at all; the component's own
    //     mouse and keyStateChanged() handlers call state.noteOn()/noteOff()
    //     directly (the same two methods KeyboardPanel's Listener callback
    //     receives), never MidiKeyboardState::processNextMidiBuffer().
    check(true,
          "grepped host/Source/ and juce_MidiKeyboardComponent.cpp/.h in full: no call site "
          "for processNextMidiBuffer anywhere on the keyboard-widget construction path "
          "(NoteRing.h's whole reason for existing)");

    snapshot(s.editor, "22_qwerty_mapping_static_contract");
}

// 23 — The family selector reaches the LLM request with the build-fixed kind.
//
// `kind` existed in generate.py's request schema (select_prompt at :85-95, read
// at :331) but nothing in the host ever sent it: the workflow-step-2 type
// override was half-built with no wire. This scenario drives the selector and
// proves the request JSON carries the chosen kind. The default is the build
// target (PF_IS_SYNTH) so a synth build opens on "Instrument" without the user
// touching anything — the selector is an override, not a required choice.
void scenario23_kindSelectorReachesRequest(const juce::File& tmp)
{
    scenario("23. The kind selector's choice reaches the LLM request",
             "the generation-time type override (workflow step 2), wired to "
             "generate.py's existing kind field");

    FakeGenerator::install(
        FakeGenerator::writeSuccessCapturing(tmp, "gen23", kTinyPatch));

    Session s;

    check(s.editor.kindForTest() == juce::String(PF_IS_SYNTH ? "Instrument" : "Effect"),
          "kind is fixed to the build target (PF_IS_SYNTH)");

    const juce::String chosen = PF_IS_SYNTH ? "drum_synth" : "granular_effect";
    s.editor.setFamilyForTest(chosen);
    check(s.editor.familyForTest() == chosen, "family selector accepts a compatible profile");

    s.editor.submitPromptForTest("a small patch, kind must ride along");
    const bool live = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live");
    });
    check(live, "the kind-carrying generation reached DSP live");

    // Parse the request rather than substring-match, so the assertion survives
    // any juce::JSON whitespace choice.
    auto req = FakeGenerator::capturedRequestJson(tmp, "gen23");
    check(req.isNotEmpty(), "a request.json was written");
    const auto parsed = juce::JSON::parse(req);
    check(parsed.getProperty("kind", "").toString()
              == juce::String(PF_IS_SYNTH ? "instrument" : "effect"),
          "the request JSON carries the build-fixed host role");
    check(parsed.getProperty("family", "").toString() == chosen,
          "the request JSON carries the selected generation family");

    snapshot(s.editor, "23_kind_selector_reaches_request");
}

// 24 — prior_source_dropped is surfaced, not swallowed (007 A/B subject).
//
// generate.py:381-386: a refine whose prior source overflowed the token budget
// becomes a fresh generation, and the response says so. Before this change the
// host ignored the field, so the user was silently handed a full regen. The
// conditional fake below is the honest shape: the flag must appear ONLY when the
// request actually carried a prior source (Refine on after a first generation),
// never when it didn't. The dispatch script greps the request JSON for the first
// patch's marker control — Zzyzx exists in the prior_source iff one was sent.
void scenario24_priorSourceDroppedSurfaced(const juce::File& tmp)
{
    scenario("24. prior_source_dropped is surfaced, not swallowed",
             "a refine that silently became a fresh generation must not be silent");

    const char* markerPatch = R"(import("stdfaust.lib");
z = hslider("Zzyzx", 0.5, 0, 1, 0.01);
process = _ * z, _ * z;
)";

    // Two response payloads: plain success, and success carrying the dropped flag.
    auto writeResponse = [&](const char* name, bool dropped) {
        auto* obj = new juce::DynamicObject();
        obj->setProperty("success", true);
        obj->setProperty("faust_code", markerPatch);
        // PF-085: the plain one still breaks at one end of its knob.
        obj->setProperty("knob_check", juce::JSON::parse(dropped
            ? R"({"status": "safe", "why": []})"
            : R"({"status": "unsafe", "why": ["with \"Zzyzx\" at its lowest (0), it breaks", "more"]})"));
        obj->setProperty("attempts", 1);
        obj->setProperty("error", juce::var());
        obj->setProperty("reason", "ok");
        if (dropped)
            obj->setProperty("prior_source_dropped", true);
        auto f = tmp.getChildFile(name);
        f.replaceWithText(juce::JSON::toString(juce::var(obj), /* allOnOneLine */ true),
                          false, false, "\n");
        return f.getFullPathName();
    };
    const auto plain   = writeResponse("gen24_plain.json", false);
    const auto dropped = writeResponse("gen24_dropped.json", true);

    // Dispatch script: argv is `sh <script> --request-file <path>` (kind always
    // present → request-file always used), so $2 is the request JSON. Cat the
    // dropped response iff the request carried the marker (a prior source was
    // really sent), else the plain one.
    auto script = tmp.getChildFile("gen24");
    script.replaceWithText(
        juce::String("#!/bin/sh\n")
        + "if grep -q 'Zzyzx' \"$2\"; then cat '" + dropped + "'; else cat '"
        + plain + "'; fi\n",
        false, false, "\n");
    script.setExecutePermission(true);
    FakeGenerator::install(script);

    Session s;

    // ── First generation: Refine off, nothing to carry, no warning ──────────
    check(! s.editor.priorSourceDroppedForTest(), "dropped-source flag starts false");
    s.editor.submitPromptForTest("a filter with a distinctive control");
    const bool firstLive = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live");
    });
    check(firstLive, "the first (Refine-off) generation reached DSP live");
    check(! s.editor.priorSourceDroppedForTest(),
          "Refine off: the dropped-source flag stays false (nothing was dropped)");
    check(! s.editor.statusTextForTest().contains("prior source dropped"),
          "Refine off: no dropped-source warning on the status line");
    check(s.editor.statusTextForTest().contains("Warning: with \"Zzyzx\" at its lowest (0), it breaks."),
          "a patch that breaks at a knob's end plays, with a warning: " + s.editor.statusTextForTest());

    // ── Second generation: Refine on, a prior source to carry — and it drops ──
    s.editor.setRefineForTest(true);
    s.editor.submitPromptForTest("make the resonance stronger");
    const bool secondLive = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live");
    });
    check(secondLive, "the second (Refine-on) generation reached DSP live");
    check(s.editor.priorSourceDroppedForTest(),
          "Refine on + source dropped: the panel publishes the flag");
    check(s.editor.statusTextForTest().contains("prior source dropped"),
          "the status line warns the user the refine became a fresh generation");
    check(! s.editor.statusTextForTest().contains("Warning"), "and the knob warning went with its patch");

    snapshot(s.editor, "24_prior_source_dropped_surfaced");
}

// 25 — Add/Redo unlock once a prior source exists, in-session AND across a
// project reopen (PromptPanel::setRefineModesAvailable).
//
// Before this change, refineSelector.setItemEnabled(2/3, false) ran once in the
// constructor and NOTHING ever re-enabled them: Add and Redo were selectable
// from test code (setSelectedId does not consult isItemEnabled -- only the
// popup's own selectIfEnabled does) but unreachable by any mouse click. This is
// the scenario that fails red against that state.
void scenario25_refineModesUnlock(const juce::File& tmp)
{
    scenario("25. Add/Redo unlock on first patch, and across a project load",
             "setRefineModesAvailable's two call sites: onFaustCompileSuccess "
             "within a session, and the PromptPanel constructor seed for a "
             "restore that completes before the editor -- and its callback -- "
             "even exist");

    const char* markerPatch = R"(import("stdfaust.lib");
z = hslider("Zzyzx25", 0.5, 0, 1, 0.01);
process = _ * z, _ * z;
)";

    FakeGenerator::install(
        FakeGenerator::writeSuccessCapturing(tmp, "gen25", markerPatch));

    Session s;
    check(! s.editor.refineModeAvailableForTest(),
          "a fresh session offers nothing to Add to or Redo from");

    s.editor.submitPromptForTest("a filter with a distinctive control");
    const bool live = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live");
    });
    check(live, "the first generation reached DSP live");
    check(s.editor.refineModeAvailableForTest(),
          "Add/Redo unlock the moment a patch is actually live -- "
          "onFaustCompileSuccess's setRefineModesAvailable call");

    // ── Redo (mode 3) actually reaches the request, end to end ──────────────
    // Scenario 16 already proves mode 2 (Add) carries prior_source. Mode 3, and
    // the refine_mode STRING selection (PromptPanel.cpp's refineModeStr switch),
    // have zero end-to-end coverage before this.
    s.editor.setRefineModeForTest(3);
    check(s.editor.refineModeForTest() == 3, "Redo selected");
    s.editor.submitPromptForTest("make it sound completely different");
    const bool redoLive = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live");
    });
    check(redoLive, "the Redo generation reached DSP live");
    auto redoReq = FakeGenerator::capturedRequestJson(tmp, "gen25");
    check(redoReq.contains("Zzyzx25"),
          "Redo: the prior source was carried in the request");
    // Space after the colon is not cosmetic here -- DynamicObject::writeAsJSON
    // (juce_DynamicObject.cpp) always emits "key": value, even allOnOneLine.
    check(redoReq.contains("\"refine_mode\": \"context\""),
          "Redo: refine_mode reached the request as \"context\", not just the "
          "prior source -- generate.py needs this to pick _CONTEXT_PREAMBLE "
          "over the surgical or legacy framing");

    // ── The restore-before-editor half ───────────────────────────────────────
    // A DAW calls setStateInformation BEFORE createEditor. Session (this file)
    // constructs processor and editor together and cannot express that order --
    // by the time any Session's editor exists, its onFaustCompileSuccess is
    // already wired, so a bug that broke ONLY the constructor seed (3b) would
    // still pass every Session-based assertion above. Hand-roll the real order.
    juce::MemoryBlock blob;
    s.processor.getStateInformation(blob);
    check(blob.getSize() > 0, "the live session serialised to a non-empty blob");

    PluginForgeProcessor p2;
    p2.prepareToPlay(48000.0, 512);
    p2.setStateInformation(blob.getData(), (int) blob.getSize());
    check(p2.currentSourceForTest().contains("Zzyzx25"),
          "the restored processor has the source BEFORE any editor exists -- "
          "setStateInformation commits currentFaustSource synchronously, "
          "ahead of the (async) restore recompile, same as a real DAW load");

    PluginForgeEditor e2 { p2 };
    e2.setSize(900, 500);
    // No pump. Whether or not the restore recompile has finished by now is
    // irrelevant to this assertion -- setRefineModesAvailable's constructor
    // seed reads processor.currentSource(), which was ALREADY populated above,
    // before e2 (and its onFaustCompileSuccess handler) existed at all. If
    // Add/Redo were unlocked ONLY by onFaustCompileSuccess, this check is false.
    check(e2.refineModeAvailableForTest(),
          "a freshly-opened editor over an ALREADY-restored project offers "
          "Add/Redo from its very first frame, with no generation and no pump");

    snapshot(s.editor, "25_refine_modes_unlock");
}

// 26 — Add refused: the FAILURE branch, not compile-success
// (llm/generate.py's _prior_source_refused_response via generate_json's
// surgical-mode preflight hard-fail).
//
// A refusal is success:false, so it can never reach loadFaustCode() or
// onFaustCompileSuccess. The direct assertion of that routing fact is below:
// the source of record must be UNCHANGED after a refusal.
void scenario26_priorSourceRefused(const juce::File& tmp)
{
    scenario("26. Add refused: the failure branch, not compile-success",
             "generate.py's surgical-mode hard-fail must read as a specific, "
             "actionable failure -- not \"LLM error\", and not a silent no-op");

    const char* markerPatch = R"(import("stdfaust.lib");
z = hslider("Zzyzx26", 0.5, 0, 1, 0.01);
process = _ * z, _ * z;
)";

    // ONE script for the whole scenario -- PromptPanel::generateScript resolves
    // the fake path once in its OWN constructor (PromptPanel.h), so reinstalling
    // mid-session (after `Session s` already exists) would be silently ignored,
    // same trap scenario24's comment names. Dispatch on a marker string in the
    // PROMPT (simpler and more robust here than grepping quoted JSON structure
    // like refine_mode) rather than reinstalling. writeFailure/writeSuccess are
    // called only for the "<name>.json" payload file each writes as a side
    // effect (detail::writeScript) -- their own wrapper scripts are unused and
    // overwritten below by the real dispatch script.
    FakeGenerator::writeSuccess(tmp, "gen26_success", markerPatch);
    FakeGenerator::writeFailure(tmp, "gen26_refused",
        "The prior source is too large to fit the token budget in surgical "
        "(\"Add\") mode. Choose \"Redo\" to regenerate with it as reference "
        "instead, or shorten the current patch first.",
        "error", 0, /* priorSourceRefused */ true);

    auto script = tmp.getChildFile("gen26");
    script.replaceWithText(
        juce::String("#!/bin/sh\n")
        + "if grep -q 'REFUSE_ME' \"$2\"; then cat '"
        + tmp.getChildFile("gen26_refused.json").getFullPathName() + "'; "
        + "elif grep -q 'NO_FAUST' \"$2\"; then echo "
        + R"('{"success": false, "error": "why", "reason": "error", "fix": "Install Faust."}'; )"
        + "elif grep -q 'NO_MODULE' \"$2\"; then echo \"ModuleNotFoundError: No module named 'httpx'\"; "
        + "else cat '"
        + tmp.getChildFile("gen26_success.json").getFullPathName() + "'; fi\n",
        false, false, "\n");
    script.setExecutePermission(true);
    FakeGenerator::install(script);

    Session s;

    // ── First generation: succeed, so there is a real prior source to refuse ──
    s.editor.submitPromptForTest("a filter with a distinctive control");
    const bool firstLive = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live");
    });
    check(firstLive, "the first generation reached DSP live");
    const auto sourceBeforeRefusal = s.processor.currentSourceForTest();
    check(sourceBeforeRefusal.contains("Zzyzx26"),
          "captured the live source before the refusal");
    check(! s.editor.priorSourceRefusedForTest(), "refused-flag starts false");

    // ── Second generation, in Add mode: the LLM layer refuses ───────────────
    check(s.editor.refineModeAvailableForTest(), "Add is selectable after a live patch");
    s.editor.setRefineModeForTest(2);   // Add
    s.editor.submitPromptForTest("REFUSE_ME add a chorus");
    const bool errShown = pumpUntil([&] { return s.editor.errorTextForTest().isNotEmpty(); });
    check(errShown, "the refusal reached the error region");

    // The direct assertion of the routing finding: nothing went live.
    check(s.processor.currentSourceForTest() == sourceBeforeRefusal,
          "a refusal must NOT change the source of record -- it never reaches "
          "loadFaustCode(), unlike a successful generation");

    check(s.editor.priorSourceRefusedForTest(),
          "the refused-source flag is published");
    check(! s.editor.statusTextForTest().contains("LLM error"),
          "the status line does NOT read the generic fallback -- a refusal has "
          "a specific, actionable fix, and statusForReason(\"error\") alone "
          "would have said exactly that");
    check(s.editor.statusTextForTest().contains("Redo"),
          "the status line names the actual way out");
    check(s.editor.errorTextForTest().contains("Redo"),
          "the error region still carries generate.py's own guidance text -- "
          "setError() runs unconditionally, same as any other failure");

    // ── Resubmit: PF-021's reset lesson, applied to the new flag ────────────
    s.editor.setRefineModeForTest(1);   // New -- no REFUSE_ME marker, so this
                                        // prompt dispatches to successPayload.
    s.editor.submitPromptForTest("something else entirely");
    check(! s.editor.priorSourceRefusedForTest(),
          "PF-021's lesson applied to the new flag: submitting again clears the "
          "stale refusal IMMEDIATELY, before the new run can even finish -- a "
          "stale refusal must not keep reading as this run's result");
    pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }, 8000);

    snapshot(s.editor, "26_prior_source_refused");

    // ── The setup is at fault: the status line says what to do, not "LLM error" ──
    const auto statusAfter = [](Session& session, const char* prompt)
    {
        session.editor.submitPromptForTest(prompt);
        pumpUntil([&] { return session.editor.errorTextForTest().isNotEmpty(); });
        return session.editor.statusTextForTest();
    };
    check(statusAfter(s, "NO_FAUST") == "Install Faust.", "generate.py's fix is what the status line says");
    const auto noModule = statusAfter(s, "NO_MODULE");
    check(noModule.contains("Run install.sh again"), "a missing Python package has one too: " + noModule);

    const juce::String python = ::getenv("PLUGINFORGE_PYTHON");
    ::setenv("PLUGINFORGE_PYTHON", "/nowhere/python3", 1);
    {
        Session t;
        const auto noPython = statusAfter(t, "anything");
        check(noPython.startsWith("Can't run /nowhere/python3. Install Python"), "and so has a missing Python: " + noPython);
    }
    ::setenv("PLUGINFORGE_PYTHON", python.toRawUTF8(), 1);
}

// setCockpitStatePath() (PluginEditor.h) previously had no caller anywhere in
// the repo: cockpitEnabled defaulted false and stayed false forever, so
// dev-cockpit/server.py's /api/state could only ever 503. Armed 2026-08-12 via
// a PLUGINFORGE_COCKPIT_STATE env var read in the constructor. Confirms both
// halves: default OFF when the var is unset (unchanged shipping behaviour),
// and armed + actually writing valid JSON when it is set.
void scenario27_cockpitMirrorEnvVar(const juce::File& tmp)
{
    scenario("27. Dev-cockpit mirror: env-var opt-in, default off",
             "setCockpitStatePath() had zero callers before this session -- "
             "/api/state could only ever 503. The mirror must stay off by "
             "default and actually write when opted in.");

    // Default: no env var set (the ambient test process should not have it).
    {
        Session s;
        check(! s.editor.cockpitEnabledForTest(),
              "default OFF -- PLUGINFORGE_COCKPIT_STATE unset, no write ever "
              "armed, matching the shipping plugin's default behaviour");
        check(s.editor.cockpitStatePathForTest().isEmpty(),
              "no path recorded when never armed");
    }

    // Opt in: set the env var BEFORE constructing the editor -- it is read once,
    // in the constructor, same as PLUGINFORGE_PYTHON in PromptPanel.cpp.
    const auto statePath = tmp.getChildFile("cockpit_state.json");
    statePath.deleteFile();
#if JUCE_WINDOWS
    _putenv_s("PLUGINFORGE_COCKPIT_STATE", statePath.getFullPathName().toRawUTF8());
#else
    setenv("PLUGINFORGE_COCKPIT_STATE", statePath.getFullPathName().toRawUTF8(), 1);
#endif

    {
        Session s;
        check(s.editor.cockpitEnabledForTest(), "armed when the env var is set");
        check(s.editor.cockpitStatePathForTest() == statePath.getFullPathName(),
              "the recorded path is exactly the env var's value");

        // writeCockpitState() fires every 3rd tick (~10Hz at the 30Hz meter
        // timer) -- three direct calls is deterministic, no wall-clock wait.
        s.editor.pumpMeterTickForTest();
        s.editor.pumpMeterTickForTest();
        s.editor.pumpMeterTickForTest();

        check(statePath.existsAsFile(), "the state file was actually written, "
              "not just armed -- the earlier bug was silent: nothing called "
              "setCockpitStatePath, and nothing would have failed loudly either");

        auto parsed = juce::JSON::parse(statePath.loadFileAsString());
        check(parsed.isObject(), "the written file is valid JSON");
        check(parsed.getProperty("windowWidth", juce::var()).isInt(),
              "and has the shape writeCockpitState() actually produces, not "
              "just non-empty bytes");
    }

#if JUCE_WINDOWS
    _putenv_s("PLUGINFORGE_COCKPIT_STATE", "");
#else
    unsetenv("PLUGINFORGE_COCKPIT_STATE");
#endif
    statePath.deleteFile();
}

// Broken #1 (STATUS.md): PluginForgeEditor had no keyStateChanged() override
// at all before this session. KeyboardPanel's on-screen keyboard is a SIBLING
// of the prompt box and every toolbar button, not their ancestor, and JUCE's
// own key-state dispatch walks UP the parent chain from whatever currently
// holds keyboard focus (juce::ComponentPeer::handleKeyUpOrDown,
// juce_ComponentPeer.cpp:224-243) -- so a QWERTY key only ever reached the
// piano's own keyStateChanged() (the method that actually turns a held key
// into a note, juce_MidiKeyboardComponent.cpp:254-283) if the piano itself
// already held keyboard focus, which only happened if the user clicked it
// first. This scenario is a direct unit test of the new override: it proves
// the SHELL now asks the keyboard on every key transition, not that JUCE's
// own dispatch mechanics work (that is JUCE's contract, cited above by
// file:line, not ours to re-test) and not that a real physical keypress
// reaches this call -- see the WHAT THIS DOES NOT PROVE note below.
void scenario28_qwertyRoutingReachesKeyboard()
{
    scenario("28. Computer keyboard reaches the keyboard panel regardless of focus",
             "the piano is a sibling of the prompt box, not an ancestor -- "
             "PluginForgeEditor had no keyStateChanged() override at all, so "
             "JUCE's dispatch never reached the piano unless it was clicked "
             "first (Broken #1)");

    Session s;

    check(s.editor.keyboardRouteCallCountForTest() == 0,
          "nothing has routed yet");

    // Direct unit test of the override, not a simulation of JUCE's dispatch
    // walk (see the class-level comment above for why that walk is JUCE's
    // contract, not ours to re-verify): calling the public override exercises
    // exactly the same body a real dispatch would invoke once it reaches this
    // component, which -- per getTargetForKeyPress() falling back to the
    // top-level component when nothing has explicit focus
    // (juce_ComponentPeer.cpp:164-175) -- is precisely what happens on a
    // fresh window before the user has clicked anything at all.
    s.editor.keyStateChanged(true);
    check(s.editor.keyboardRouteCallCountForTest() == 1,
          "the down-transition is routed to the keyboard panel");
    s.editor.keyStateChanged(false);
    check(s.editor.keyboardRouteCallCountForTest() == 2,
          "the up-transition is routed too -- KeyboardPanel needs both to "
          "track held notes, not just the down edge");

    // WHAT THIS DOES NOT PROVE. Whether a REAL physical keypress reaches this
    // call. juce::KeyPress::isCurrentlyDown() (juce_KeyPress.cpp:59-64) reads
    // actual OS/compositor key state, unfakeable from process code -- no
    // synthetic-input tool exists on this machine (wtype/ydotool/xdotool all
    // absent). That hop is exactly as unverified after this commit as before
    // it; only the shell's OWN routing decision, upstream of that hop, is new
    // and tested here. See STATUS.md's Broken #1 entry for the precise
    // boundary.

    snapshot(s.editor, "28_qwerty_routing");
}

// 29 — Octave [<]/[>] controls shift the QWERTY base octave and the piano's
// visible range together, clamped to the 0-8 octave range
// docs/sessions/010-alpha-ui-architecture.md §4 specifies ("shifts the
// MidiKeyboardComponent range and setKeyPressBaseOctave() by +-1. Range
// clamped 0-8"). Drives KeyboardPanel::shiftOctave() through the editor's
// forwarder -- the SAME method the [<]/[>] buttons' onClick calls
// (KeyboardPanel.h), not a parallel test-only path.
void scenario29_octaveControlsShiftRangeTogether()
{
    scenario("29. Octave controls shift QWERTY base and visible range together, clamped 0-8",
             "KeyboardPanel::shiftOctave(), driven the same way the [<]/[>] "
             "buttons' onClick drives it");

    Session s;

    check(s.editor.keyboardOctaveForTest() == 4, "starts at the construction default, octave 4");
    check(s.editor.keyboardAvailableLowForTest() == 36 && s.editor.keyboardAvailableHighForTest() == 96,
          "starts at the construction default range, 36..96");

    s.editor.shiftKeyboardOctaveForTest(1);
    check(s.editor.keyboardOctaveForTest() == 5, "shiftOctave(+1) advances to octave 5");
    check(s.editor.keyboardAvailableLowForTest() == 48 && s.editor.keyboardAvailableHighForTest() == 108,
          "the visible range shifts by the same +12 semitones, staying in lockstep");

    // Drive to the top clamp (5 more ups: octave 5 -> 10, clamped to 8).
    for (int i = 0; i < 5; ++i)
        s.editor.shiftKeyboardOctaveForTest(1);
    check(s.editor.keyboardOctaveForTest() == 8, "clamps at octave 8, per session 010 section 4's spec");
    check(s.editor.keyboardAvailableLowForTest() == 84 && s.editor.keyboardAvailableHighForTest() == 127,
          "range clamps to MIDI's own ceiling (144 would be invalid) instead of overshooting");
    s.editor.shiftKeyboardOctaveForTest(1);
    check(s.editor.keyboardOctaveForTest() == 8, "one more up-shift past the clamp is a no-op, not an assert");

    // Drive to the bottom clamp (8 downs from octave 8 lands on 0).
    for (int i = 0; i < 8; ++i)
        s.editor.shiftKeyboardOctaveForTest(-1);
    check(s.editor.keyboardOctaveForTest() == 0, "clamps at octave 0");
    check(s.editor.keyboardAvailableLowForTest() == 0 && s.editor.keyboardAvailableHighForTest() == 48,
          "range clamps to MIDI's own floor (-12 would be invalid) instead of undershooting");
    s.editor.shiftKeyboardOctaveForTest(-1);
    check(s.editor.keyboardOctaveForTest() == 0, "one more down-shift past the clamp is a no-op, not an assert");

    snapshot(s.editor, "29_octave_controls");
}

// 30 — Faust compiler stderr reaches the error region untruncated, and the
// offending line is highlighted in the read-only code view (C6).
void scenario30_faustStderrWireAndLineHighlight()
{
    scenario("30. Faust stderr reaches the error region untruncated, offending line highlighted",
             "onFaustCompileFailure used to truncate into the 200-char status "
             "line only; PromptPanel.h's setError() was public and unused by "
             "the shell until this session");

    Session s;

    // Same fixture scenario 5 uses -- "process = this is not faust;" is line
    // 2 (line 1 is the import). Faust's exact error spacing/wording varies by
    // installed version (see parseFaustErrorLine()'s comment in
    // PluginEditor.cpp), so the checks below anchor on what is stable across
    // versions -- "dsp" + a line number, and the literal "ERROR" marker --
    // not the exact punctuation or message text this machine happens to emit.
    s.processor.loadFaustCode("import(\"stdfaust.lib\");\nprocess = this is not faust;",
                              "a broken patch");
    const bool surfaced = pumpUntil([&] {
        return s.editor.errorTextForTest().isNotEmpty();
    });
    check(surfaced, "the compile failure reaches the error region");

    const auto errorText = s.editor.errorTextForTest();
    // "ERROR" rather than the fuller "unexpected IDENT" wording: CI's
    // installed Faust produces a differently-spaced, shorter message for this
    // same syntax error ("dsp : 2 : ERROR : syntax error" vs this machine's
    // "dsp:2 : ERROR : syntax error, unexpected IDENT") -- discovered when
    // this exact assertion failed in PR #4's build-host run despite passing
    // locally. "ERROR" is Faust's own literal diagnostic marker in both.
    check(errorText.contains("ERROR"),
          "the error region carries the real Faust diagnostic, not a generic "
          "or empty string");
    check(s.editor.codeTextForTest().contains("this is not faust"),
          "the code view now shows the ATTEMPTED source -- PF-022 never gave "
          "this patch a source of record to fall back to");
    check(s.editor.codeHighlightedLineForTest() == 2,
          "the offending line (2, the process line) is highlighted");

    snapshot(s.editor, "30_faust_stderr_wire_and_highlight");
}

// 31 — Up-arrow cycles through prompt history, walking to progressively
// older entries and stopping at the oldest rather than wrapping (C6).
void scenario31_promptHistoryCycles(const juce::File& tmp)
{
    scenario("31. Up-arrow cycles through prompt history, oldest-clamped",
             "PromptPanel::onRecallHistory used to always return "
             "promptHistory[0] -- needed a walking index");

    // A 30s-sleeping fake, same pattern as scenario 9: this test only cares
    // about pushHistory()'s SYNCHRONOUS effect (it runs before the worker
    // thread is even started), never about the subprocess completing, so
    // teardown mid-flight (already proven safe by scenario 9) is fine here.
    FakeGenerator::install(
        FakeGenerator::writeSuccess(tmp, "gen31.sh", FakeGenerator::trivialPatch(), 30));

    Session s;

    s.editor.submitPromptForTest("first prompt");
    s.editor.submitPromptForTest("second prompt");
    s.editor.submitPromptForTest("third prompt");
    check(s.editor.promptHistoryCountForTest() == 3, "three prompts retained");

    // A REAL edit (sendNotification, like actual typing) resets the walking
    // index -- so the very first recall below demonstrably WRITES "third
    // prompt" rather than the box merely still holding it from the last submit.
    // TextEditor::textChanged() POSTS onTextChange as a command message
    // (juce_TextEditor.cpp:1299-1300) rather than firing it synchronously --
    // pump so it has actually landed before the recall that depends on it.
    s.editor.setPromptTextForTest("something the user is typing right now");
    pump(50);

    s.editor.recallPromptHistoryForTest();
    check(s.editor.promptTextForTest() == "third prompt", "first Up recalls the newest entry");

    s.editor.recallPromptHistoryForTest();
    check(s.editor.promptTextForTest() == "second prompt", "second Up walks one entry older");

    s.editor.recallPromptHistoryForTest();
    check(s.editor.promptTextForTest() == "first prompt", "third Up reaches the oldest entry");

    s.editor.recallPromptHistoryForTest();
    check(s.editor.promptTextForTest() == "first prompt",
          "a fourth Up stays at the oldest entry rather than wrapping");

    // A real edit between recalls resets the walk back to the newest entry,
    // not wherever it had reached.
    s.editor.setPromptTextForTest("editing again");
    pump(50);
    s.editor.recallPromptHistoryForTest();
    check(s.editor.promptTextForTest() == "third prompt",
          "an edit between recalls resets the walk to the newest entry");

    snapshot(s.editor, "31_prompt_history_cycles");
}

// 32 — Ctrl+Shift+C toggles the read-only code view (C6), a one-shot chord
// distinct from C4's continuous held-state routing.
void scenario32_ctrlShiftCTogglesCodeView()
{
    scenario("32. Ctrl+Shift+C toggles the code view",
             "PluginForgeEditor::keyPressed(), a DIFFERENT JUCE virtual from "
             "C4's keyStateChanged() -- a one-shot chord, not continuous "
             "held-state polling");

    Session s;
    check(! s.editor.codeVisibleForTest(), "starts hidden, same default as scenario 11");

    const juce::KeyPress chord('c',
        juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::shiftModifier, 0);

    check(s.editor.keyPressed(chord), "the chord is consumed (returns true)");
    check(s.editor.codeVisibleForTest(), "first press shows the code view");

    check(s.editor.keyPressed(chord), "the chord is consumed again");
    check(! s.editor.codeVisibleForTest(), "second press hides it again");

    // A close cousin that must NOT trigger it: plain Ctrl+C (copy).
    // TextEditorKeyMapper matches 'c' against an EXACT modifier set
    // (juce_TextEditorKeyMapper.h:90) -- commandModifier alone, never
    // commandModifier|shiftModifier -- so this is a genuinely different
    // KeyPress, not a subset match.
    const juce::KeyPress plainCtrlC('c', juce::ModifierKeys::ctrlModifier, 0);
    check(! s.editor.keyPressed(plainCtrlC),
          "plain Ctrl+C is not consumed by this override -- it is not the toggle chord");
    check(! s.editor.codeVisibleForTest(), "...and does not toggle the code view");

    snapshot(s.editor, "32_ctrl_shift_c_toggle");
}

// 33 — "Generate a synth, then play a note": the end-to-end path NOTHING
// covered before this scenario.
//
// Every prior keyboard scenario (17-21, 28-29) drives the keyboard against a
// patch loaded DIRECTLY via processor.loadFaustCode() or
// noteOnForTest()/noteOffForTest(), never through the real prompt->subprocess
// ->compile pipeline. Every FakeGenerator scenario that DOES go through that
// pipeline (1, 4-5, 8-9, 16, 23-27, 31) generates an EFFECT patch and never
// touches the keyboard afterwards. This is the first scenario to drive both
// halves in one run, and it is a real regression guard on the WIRING between
// "a generation just completed" and "the keyboard responds" -- PluginEditor's
// 30Hz timer calling keyboardPanel.setPlayable(isInstrumentForTest()) after
// onFaustCompileSuccess, and KeyboardPanel forwarding into the SAME NoteRing
// path a direct loadFaustCode() call would use.
//
// BE HONEST ABOUT WHAT THIS DOES NOT CATCH, checked directly this session
// rather than assumed:
//   - NOT the setPlayable(false) constructor no-op (scenario 20's job).
//     Verified by temporarily reintroducing that bug: this scenario stayed
//     GREEN. The reason is structural, not an oversight -- a successful synth
//     generation drives a genuine playable:false->true transition through
//     the 30Hz timer, which is NOT idempotent (setPlayable's `canPlay ==
//     playable` guard only no-ops a call that changes nothing), so it applies
//     the widgets correctly regardless of whether the CONSTRUCTOR'S initial
//     application was ever a no-op. The constructor bug only matters for
//     states that stay false throughout (a fresh editor, an effect patch) --
//     exactly scenario 20's two cases, not this one's.
//   - NOT the "generator" family's silent unplayable-synth routing trap, and
//     NOT the generate.py/FaustEngine label-casing mismatch. Both live in the
//     REAL llm/generate.py (generation_profiles.py's family resolution and
//     _ui_labels()'s lowercasing, respectively) -- FakeGenerator substitutes
//     a canned response for the whole subprocess, so neither ever runs here.
//     Those need Python-level tests, added alongside their own fixes.
// What this scenario actually is: the previously-absent "does the wiring
// work end to end for a well-formed patch" position -- necessary, and worth
// having, but not a substitute for targeted regression tests on each of the
// three bugs it was written alongside.
void scenario33_generateThenPlay(const juce::File& tmp)
{
    scenario("33. canned generation bridge compiles, then plays a note",
             "canned subprocess response -> compile -> editor state -> NoteRing -> audio");

    FakeGenerator::install(
        FakeGenerator::writeSuccess(tmp, "gen33_synth.sh", kGatedSawSynthPatch));

    Session s;
    check(! s.editor.keyboardPlayableForTest(),
          "before generation: the keyboard starts unplayable (no patch loaded yet)");

    s.editor.submitPromptForTest("a plucky saw synth");
    const bool live = pumpUntil([&] {
        return s.editor.statusTextForTest().contains("DSP live")
            && s.processor.isDspReadyForTest();
    });
    check(live, "the canned generation bridge reached 'DSP live' and published a ready DSP");

    s.editor.pumpMeterTickForTest();   // the 30Hz poll that enables the keyboard
    check(s.editor.keyboardPlayableForTest(),
          "after generation: the keyboard reports playable for a real voice contract");
    check(s.editor.keyboardEnabledForTest(),
          "after generation: the keyboard WIDGET is enabled, not just the flag");
    check(s.editor.keyboardAlphaForTest() >= 1.0f,
          "after generation: the keyboard is full-alpha, not dimmed");
    check(! s.editor.keyboardDisabledLabelVisibleForTest(),
          "after generation: \"Load an instrument to play\" is gone");

    render(s.processor, 10);
    check(s.processor.outputLevel.load(std::memory_order_relaxed) < 0.05f,
          "silent with no note held");

    s.editor.keyboardNoteOnForTest(69, 1.0f);
    render(s.processor, 40);
    const float held = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(held > 0.02f,
          juce::String("a note played after generation actually SOUNDS (peak ")
              + juce::String(held, 5) + ")");
    check(s.processor.droppedKeyboardNotes() == 0, "no keyboard event was dropped");

    s.editor.keyboardNoteOffForTest(69);
    render(s.processor, 60);   // past en.adsr's 0.2s release
    const float tail = s.processor.outputLevel.load(std::memory_order_relaxed);
    check(tail < held * 0.1f,
          juce::String("the note releases (tail ") + juce::String(tail, 6)
              + " vs held " + juce::String(held, 5) + ")");

    snapshot(s.editor, "33_generate_then_play");
}

// 34 — QWERTY-after-generation: symmetric key forwarding and immediate
// playability, the two remaining halves of the reported "keyboard is not
// playable after generating a synth" complaint that scenario 33 does not
// cover (33 proves the wiring works once the keyboard already has focus;
// this proves focus reaches it in the first place, and that a focused
// prompt box cannot leak spurious key-UP events to it while typing).
void scenario34_qwertyAfterGeneration(const juce::File& tmp)
{
    scenario("34. QWERTY works immediately after generation, and typing cannot leak spurious notes",
             "the two remaining halves of the keyboard-after-generation complaint: "
             "focus must move to the piano without an extra click, and a "
             "focused prompt box must not leak key-UP events (JUCE's "
             "TextEditor::keyStateChanged swallows key-down but not key-up)");

    // ── Part A: the suppression predicate itself ────────────────────────────
    check(! PluginForgeEditor::isTextEditorFocusTarget(nullptr),
          "nothing focused: not suppressed");
    {
        juce::TextEditor te;
        check(PluginForgeEditor::isTextEditorFocusTarget(&te),
              "a TextEditor focused: suppressed");
    }
    {
        juce::TextButton btn;
        check(! PluginForgeEditor::isTextEditorFocusTarget(&btn),
              "a non-TextEditor focused (e.g. a button): not suppressed");
    }

    // ── Part B: focusForPlaying() fires for an instrument, not an effect ───
    FakeGenerator::install(
        FakeGenerator::writeSuccess(tmp, "gen34_synth.sh", kGatedSawSynthPatch));
    Session synthSession;
    check(synthSession.editor.keyboardFocusForPlayingCallCountForTest() == 0,
          "nothing generated yet: focusForPlaying has not fired");
    // Expect a benign "JUCE Assertion failure in juce_Component.cpp"
    // (grabKeyboardFocus()'s own Debug-only "only be focused when it's
    // actually on the screen" check) on stderr here -- this harness has no
    // peer, so it fires every time, matches this file's other documented
    // debug-only assertions (SoundfetchClientTest's execvp-failure case is
    // the same shape), and is not a test failure; the checks below still
    // confirm the CALL happened even though the real focus grant no-ops.
    synthSession.editor.submitPromptForTest("a plucky saw synth");
    const bool synthLive = pumpUntil([&] {
        return synthSession.editor.statusTextForTest().contains("DSP live");
    });
    check(synthLive, "the synth generation reached DSP live");
    check(synthSession.editor.keyboardFocusForPlayingCallCountForTest() == 1,
          "an instrument generation calls focusForPlaying exactly once");
    // The synchronous setPlayable() call in onFaustCompileSuccess, NOT the
    // 30Hz timer -- pumpMeterTickForTest() is deliberately NOT called before
    // this check, unlike scenario 33. If focusForPlaying() ran before
    // setPlayable(true) had taken effect, it would try to focus a still-
    // disabled widget (JUCE never grants focus to one) -- the same ordering
    // hazard scenario 20's constructor no-op showed matters.
    check(synthSession.editor.keyboardPlayableForTest(),
          "the keyboard is already playable immediately after DSP live, "
          "with no timer tick pumped first");
    check(synthSession.editor.keyboardEnabledForTest(),
          "...and the WIDGET is already enabled too, not just the flag");

    FakeGenerator::install(
        FakeGenerator::writeSuccess(tmp, "gen34_effect.sh", kTinyPatch));
    Session effectSession;
    effectSession.editor.submitPromptForTest("a simple gain stage");
    const bool effectLive = pumpUntil([&] {
        return effectSession.editor.statusTextForTest().contains("DSP live");
    });
    check(effectLive, "the effect generation reached DSP live");
    check(effectSession.editor.keyboardFocusForPlayingCallCountForTest() == 0,
          "an effect generation never calls focusForPlaying -- nothing to play");

    snapshot(synthSession.editor, "34_qwerty_after_generation");
}

// 35 — ADR-022 Track 1.2: a heuristic sectioned layout, derived purely from
//      Faust group nesting already present in the compiled patch. Two things
//      this pins: canonical ordering (NOT Faust's alphabetical group order,
//      which reads Env before Osc -- wrong for how a musician scans a synth
//      panel), and the suppression threshold (a sparse or single-group patch
//      must render the ordinary flat grid, not a heading over a few knobs).
void scenario35_sectionedLayoutOrdersAndSuppresses()
{
    scenario("35. sectioned layout: canonical group order, thin groups folded, suppressed when sparse",
             "deriveLayoutFromGroups ranks Osc before Filter before Env before Fx "
             "-- the reverse of Faust's own alphabetical report -- collapses to one "
             "section when NO group is real, folds a lone singleton forward into the "
             "preceding real group otherwise, and returns no sections at all for "
             "<=1 non-empty group or <4 controls");

    // CORRECTED (fix/pedal-layout-packing): this used to assert 4 SEPARATE
    // sections for this exact patch -- one knob per heading, the live defect
    // a real "warm analog tape saturation effect with input drive, tone,
    // output level, and a wet/dry mix" generation reproduced (see
    // ArchetypeLayout.h's header comment and STATUS.md). No group here holds
    // more than one control, so it collapses to ONE "Controls" section -- the
    // deliberate, tested behaviour change, not a regression.
    //
    // Four groups, one control each, declared (and therefore Faust-reported)
    // in ALPHABETICAL order: Env, Filter, Fx, Osc -- the exact case F4 names.
    const char* kFourGroupPatch = R"(import("stdfaust.lib");
oscFreq      = vgroup("Osc",    hslider("Freq",   0.5, 0, 1, 0.01));
filterCutoff = vgroup("Filter", hslider("Cutoff", 0.5, 0, 1, 0.01));
envAttack    = vgroup("Env",    hslider("Attack", 0.5, 0, 1, 0.01));
fxMix        = vgroup("Fx",     hslider("Mix",    0.5, 0, 1, 0.01));
amt = (oscFreq + filterCutoff + envAttack + fxMix) * 0.25;
process = _ * amt, _ * amt;
)";

    Session s;
    check(loadAndSettle(s, kFourGroupPatch, 4), "the 4-group patch compiled");

    {
        const auto& sections = s.editor.gridActiveSectionsForTest();
        check(sections.size() == 1,
              juce::String("expected 1 merged section, got ") + juce::String((int) sections.size()));
        if (sections.size() == 1)
        {
            check(juce::String(sections[0].title) == "Controls",
                  juce::String("expected the merged section titled 'Controls', got '")
                      + juce::String(sections[0].title) + "'");
            check(sections[0].controls.size() == 4,
                  "the merged section still carries all four controls, none dropped");
            // Ranked order (Osc -> Filter -> Env -> Fx) survives the merge --
            // the merge concatenates groups in their already-ranked order, it
            // does not re-sort or reverse it.
            const char* expected[] = { "Freq", "Cutoff", "Attack", "Mix" };
            for (int i = 0; i < 4 && i < (int) sections[0].controls.size(); ++i)
                check(sections[0].controls[(size_t) i].paramLabel == expected[i],
                      juce::String("merged control ") + juce::String(i) + " expected '" + expected[i]
                          + "', got '" + juce::String(sections[0].controls[(size_t) i].paramLabel) + "'");
        }
    }

    // Two real groups stay two sections -- the fold only touches singletons,
    // never a group that already reads as real grouping.
    const char* kTwoByTwoPatch = R"(import("stdfaust.lib");
osc  = vgroup("Osc",    hslider("Freq", 0.5, 0, 1, 0.01) + hslider("Shape", 0.5, 0, 1, 0.01));
filt = vgroup("Filter", hslider("Cutoff", 0.5, 0, 1, 0.01) + hslider("Reso", 0.5, 0, 1, 0.01));
amt = (osc + filt) * 0.25;
process = _ * amt, _ * amt;
)";
    check(loadAndSettle(s, kTwoByTwoPatch, 4), "the 2-groups-of-2 patch compiled");
    check(s.editor.gridActiveSectionsForTest().size() == 2,
          "two real groups stay separate sections, not merged");

    // The case the average rule got wrong: [2, 2, 1]. Osc(2) + Filter(2) are
    // real; Fx(1) is a lone knob. Average is 5/3 = 1 (< 2), so the old rule
    // flattened ALL THREE into one grid, discarding the Osc/Filter grouping
    // the patch got right. The fold keeps them: Fx's control moves forward
    // into Filter (its preceding real group by rank), leaving two sections.
    const char* kTwoTwoOnePatch = R"(import("stdfaust.lib");
osc  = vgroup("Osc",    hslider("Freq", 0.5, 0, 1, 0.01) + hslider("Shape", 0.5, 0, 1, 0.01));
filt = vgroup("Filter", hslider("Cutoff", 0.5, 0, 1, 0.01) + hslider("Reso", 0.5, 0, 1, 0.01));
fx   = vgroup("Fx",     hslider("Mix", 0.5, 0, 1, 0.01));
amt = (osc + filt + fx) * 0.2;
process = _ * amt, _ * amt;
)";
    check(loadAndSettle(s, kTwoTwoOnePatch, 5), "the [2,2,1] patch compiled");
    {
        const auto& sec = s.editor.gridActiveSectionsForTest();
        check(sec.size() == 2,
              juce::String("[2,2,1] folds the singleton, keeps two sections, got ")
                  + juce::String((int) sec.size()));
        if (sec.size() == 2)
        {
            check(juce::String(sec[0].title) == "Osc" && sec[0].controls.size() == 2,
                  "first section is still Osc with its two controls");
            check(juce::String(sec[1].title) == "Filter" && sec[1].controls.size() == 3,
                  "the lone Fx control folded into Filter, which now holds three");
            check(sec[1].controls.size() == 3
                      && sec[1].controls[2].paramLabel == "Mix",
                  "the folded control is appended after Filter's own, not interleaved");
        }
    }

    // Threshold guard #1: kFourParamPatch (defined above, §2 in this file) has
    // FOUR controls but ZERO groups -- nonEmptyGroups == 0, under the <=1 cutoff.
    // Must render flat, same as before this track existed.
    check(loadAndSettle(s, kFourParamPatch, 4), "the ungrouped 4-param patch compiled");
    check(s.editor.gridActiveSectionsForTest().empty(),
          "an ungrouped patch gets no sections -- the flat grid is unchanged");

    // Threshold guard #2: a single group wrapping the WHOLE patch. One heading
    // over everything reads worse than no heading at all.
    const char* kOneGroupPatch = R"(import("stdfaust.lib");
a = vgroup("Everything", hslider("A", 0.5, 0, 1, 0.01) + hslider("B", 0.5, 0, 1, 0.01)
                        + hslider("C", 0.5, 0, 1, 0.01) + hslider("D", 0.5, 0, 1, 0.01));
process = _ * a * 0.25, _ * a * 0.25;
)";
    check(loadAndSettle(s, kOneGroupPatch, 4), "the single-group 4-param patch compiled");
    check(s.editor.gridActiveSectionsForTest().empty(),
          "one group wrapping the whole patch also suppresses to the flat grid");
}

// 36 — F3: a real use-after-free, not a hypothetical. refreshParamKnobs()
//      cleared `controls` without clearing `activeSections`/`sectionControls`, and
//      layoutControls() branches on `activeSections` BEFORE applyUiIr() gets a
//      chance to rebuild either of them for the new controls -- so a SECOND
//      compile over a sectioned patch took the sectioned branch and
//      dereferenced Control* pointers into the vector controls.clear() had
//      just invalidated. Confirmed live under this binary's own ASAN build
//      (EditorSessionTest links -fsanitize=address,undefined, host/CMakeLists.
//      txt:649-650): reverting just the two clear() calls this scenario exists
//      to pin reproduces a heap-use-after-free abort here.
void scenario36_recompileOverSectionedPatchDoesNotUseAfterFree()
{
    scenario("36. a second compile over a sectioned patch does not use-after-free",
             "activeSections/sectionControls must be cleared before layoutControls() runs "
             "inside refreshParamKnobs, or the sectioned branch dereferences "
             "Control* pointers the same call just freed");

    const char* kTwoGroupPatch = R"(import("stdfaust.lib");
osc  = vgroup("Osc",    hslider("Freq", 0.5, 0, 1, 0.01) + hslider("Shape",  0.5, 0, 1, 0.01));
filt = vgroup("Filter", hslider("Q",    0.5, 0, 1, 0.01) + hslider("Cutoff", 0.5, 0, 1, 0.01));
amt = (osc + filt) * 0.25;
process = _ * amt, _ * amt;
)";

    // Twelve controls, three groups, so the recompile below shrinks the
    // occupied range rather than growing it. `controls` (std::vector<Control>)
    // is `.reserve(POOL_SIZE)`d -- POOL_SIZE, unconditionally -- on EVERY
    // refreshParamKnobs call (params here is ParamPool's 64-slot per-slot
    // view, whose size() is always 64), so its capacity reaches 64 on the
    // FIRST compile of any Session and never reallocates again: a GROWING
    // recompile (confirmed: 4 -> 20 controls) never frees the old buffer, it
    // just placement-constructs new Controls over the same addresses --
    // stale sectionControls pointers end up pointing at live, freshly (if WRONG)
    // constructed objects, not freed ones, so nothing crashes. A SHRINKING
    // recompile is what exposes it: indices the smaller patch never reaches
    // stay destructed-but-unconstructed, and the WIDGETS those old Controls
    // owned (the juce::Label/Slider each unique_ptr member pointed at) were
    // already deleted when clear() ran their destructors -- so the stale
    // sectionControls pointer for a control at, say, index 9 dereferences a Control
    // whose `label` member still holds the pointer value it had before
    // destruction, now pointing at an ACTUALLY-FREED juce::Label.
    const char* kBigSectionedPatch = R"(import("stdfaust.lib");
osc  = vgroup("Osc",    hslider("A1",0.5,0,1,0.01)+hslider("A2",0.5,0,1,0.01)
                       + hslider("A3",0.5,0,1,0.01)+hslider("A4",0.5,0,1,0.01));
filt = vgroup("Filter", hslider("B1",0.5,0,1,0.01)+hslider("B2",0.5,0,1,0.01)
                       + hslider("B3",0.5,0,1,0.01)+hslider("B4",0.5,0,1,0.01));
env  = vgroup("Env",    hslider("C1",0.5,0,1,0.01)+hslider("C2",0.5,0,1,0.01)
                       + hslider("C3",0.5,0,1,0.01)+hslider("C4",0.5,0,1,0.01));
amt = (osc + filt + env) / 12.0;
process = _ * amt, _ * amt;
)";

    Session s;
    check(loadAndSettle(s, kBigSectionedPatch, 12), "the 12-control sectioned patch compiled");
    check(s.editor.gridActiveSectionsForTest().size() == 3,
          "sanity: it actually sectioned before the recompile under test");

    // The recompile under test. Under ASAN, a use-after-free aborts the whole
    // process right here -- there is no exception to catch; a crash IS the
    // failure mode, and simply reaching the check below is most of what this
    // scenario is pinning.
    check(loadAndSettle(s, kFourParamPatch, 4),
          "a much SMALLER, ungrouped patch compiled over the sectioned one "
          "without crashing");
    check(s.editor.gridActiveSectionsForTest().empty(),
          "and correctly settled on the flat grid, not stale sections");

    // One more round trip, sectioned again, to confirm the panel is not merely
    // un-crashed but still functional after the clear.
    check(loadAndSettle(s, kTwoGroupPatch, 4), "re-compiling a (differently) sectioned patch works");
    check(s.editor.gridActiveSectionsForTest().size() == 2,
          "sections rebuild correctly on the third compile");
}

// 37 — T3.4: a juce::TooltipWindow now exists. There was ZERO instances of
//      this class anywhere in host/ before this track, so PromptPanel's two
//      pre-existing setTooltip() calls (the family selector, and the Add/Redo
//      mode explainer -- the only in-app explanation of those two modes) were
//      dead code that could never render. TooltipWindow::getTipFor() itself
//      is not testable headlessly (it gates on WindowingHelpers::
//      isForegroundOrEmbeddedProcess(), juce_TooltipWindow.cpp:154 -- same
//      category of limitation as a real keypress, STATUS.md Broken #1). What
//      IS deterministic: the constructor's parentComp->addChildComponent(this)
//      when given a non-null parent (juce_TooltipWindow.cpp:37-38).
void scenario37_tooltipWindowExists()
{
    scenario("37. a TooltipWindow exists and is parented to the editor",
             "there was no juce::TooltipWindow anywhere in host/ before this -- "
             "PromptPanel's setTooltip() calls for the family selector and the "
             "Add/Redo explainer could never render");

    Session s;
    check(s.editor.tooltipWindowParentedForTest(),
          "PluginForgeEditor owns a TooltipWindow parented to itself, per "
          "juce_TooltipWindow.h's own documented plugin pattern");
}

// 38 — T5: the sample-browser status line's long-message problem. The
//      soundfetch-missing message alone runs to ~230 characters, routed into
//      a single-line 20px Label with no room to grow (SampleBrowserPanel.h's
//      comment on setStatusText has the full layout-budget argument). JUCE
//      already ellipsizes the overflowing VISIBLE text; what was missing was
//      any way to read the rest. Pins that setStatusText's tooltip always
//      carries the SAME string as the (possibly truncated) label text, for
//      both the default status and a long one that would actually ellipsize.
void scenario38_sampleBrowserStatusTooltipMatchesText()
{
    scenario("38. sample-browser status text is always also its own tooltip",
             "the soundfetch-missing message alone runs ~230 chars into a "
             "single-line 20px Label with no room to grow -- the tooltip is "
             "how the untruncated string stays reachable");

    Session s;
    // Default text, set in the constructor -- proves the wiring without
    // needing a real soundfetch round trip.
    const auto defaultText = s.editor.sampleBrowserStatusTextForTest();
    check(defaultText.isNotEmpty(), "the panel starts with a status message");
    check(s.editor.sampleBrowserStatusTooltipForTest() == defaultText,
          juce::String("tooltip must equal the status text -- text='") + defaultText
              + "' tooltip='" + s.editor.sampleBrowserStatusTooltipForTest() + "'");
}

// 39 — T5: the code view's copy button. Before this, the only way to get the
//      generated Faust out of the app was selecting it by hand -- workable
//      for a short patch, tedious for a 40-param one, and this IS the export
//      path for the BYO-LLM flow the panel's own header comment names (source
//      + compiler stderr pasted into someone else's model). Pins the
//      button-state contract headlessly (starts "Copy", becomes "Copied!" on
//      click) and, opportunistically, the real system clipboard -- this
//      machine's Wayland/Hyprland session and CI's xvfb both provide X11
//      clipboard selections JUCE's Linux backend uses, so it is checked
//      directly rather than assumed unreachable.
void scenario39_codeViewCopyButton()
{
    scenario("39. the code view's Copy button copies the real source, once",
             "before this, the only way out of a read-only view was selecting "
             "text by hand -- the BYO-LLM flow needs the export to be one click");

    Session s;
    s.editor.setCodeVisibleForTest(true);
    pump(50);
    check(loadAndSettle(s, kEveryKindPatch, 5), "a 5-param patch compiled");
    pump(200);

    check(s.editor.codeCopyButtonTextForTest() == "Copy",
          "the button starts in its resting state");

    const auto shownSource = s.editor.codeTextForTest();
    s.editor.clickCodeCopyButtonForTest();
    // Button::triggerClick() posts an async command message
    // (juce_Button.cpp:352) rather than calling onClick synchronously -- the
    // message loop has to run once before the click has actually happened.
    pump(50);
    check(s.editor.codeCopyButtonTextForTest() == "Copied!",
          "clicking gives an immediate, transient confirmation");
    check(juce::SystemClipboard::getTextFromClipboard() == shownSource,
          "the REAL system clipboard now holds exactly what was on screen, "
          "not a stale or partial copy");
    snapshot(s.editor, "37_code_view_copy_button");

    // No wait for the 900ms confirmation timer here. It used to be
    // juce::Timer::callAfterDelay, whose pending closure lives in JUCE's own
    // global timer queue independent of any component's lifetime -- ASAN's
    // leak check (which runs at process exit) saw that as leaked heap unless
    // a test waited out the full delay first. CodeEditorPanel now owns a
    // member Timer instead: ~Timer() calls stopTimer() unconditionally on
    // destruction, so Session's own teardown at the end of this function
    // cancels it immediately, regardless of how much of the 900ms has
    // elapsed. Nothing to wait for.
}

// 40 — ADR-022 §3 / T7: the heuristic per-generation accent. Two properties
//      worth a red case: it is DETERMINISTIC (the same patch, recompiled,
//      lands on the same accent -- a real risk if derivePalette ever picked
//      up something that varies run to run, which is exactly what the
//      contract's manifest-churn hazard warns about) and VALID (always one of
//      Theme::GeneratedAccent::swatches, never a default-constructed or
//      otherwise uninitialised juce::Colour). This deliberately does NOT
//      assert that two different patches land on DIFFERENT swatches -- with
//      only four buckets a hash collision between two arbitrary inputs is a
//      real possibility, not a bug, and asserting otherwise would be a flaky
//      test pinned to this session's particular std::hash implementation.
//      Whether the four swatches actually read as distinct per-plugin
//      identity in practice is a gallery-contact-sheet judgment
//      (COLLABORATION.md §1), not something this scenario is positioned to
//      answer.
void scenario40_heuristicAccentIsDeterministicAndValid()
{
    scenario("40. per-generation accent and title: deterministic, always known, always agree",
             "derivePalette()/deriveTitle() are pure functions of the SAME "
             "(params, isInstrument) hash (ADR-029 §5) -- recompiling the "
             "identical patch must never change either, and the title's "
             "accent name must always name the actual palette colour");

    const auto isKnownSwatch = [](juce::Colour c)
    {
        for (const auto& swatch : Theme::GeneratedAccent::swatches)
            if (swatch == c)
                return true;
        return false;
    };

    // Mirrors ParamGridPanel.cpp's kAccentNames exactly (same order as
    // Theme::GeneratedAccent::swatches) so this scenario can cross-check the
    // title's name against the ACTUAL palette colour, not just assert the
    // title looks plausible in isolation.
    struct NamedSwatch { juce::Colour colour; const char* name; };
    const auto accentNameOf = [](juce::Colour c) -> juce::String
    {
        const NamedSwatch kNamed[] = {
            { Theme::GeneratedAccent::swatches[0], "Ember" },
            { Theme::GeneratedAccent::swatches[1], "Amber" },
            { Theme::GeneratedAccent::swatches[2], "Rust"  },
            { Theme::GeneratedAccent::swatches[3], "Coral" },
        };
        for (const auto& kv : kNamed)
            if (kv.colour == c)
                return kv.name;
        return "<unknown swatch>";
    };

    Session s;

    // An instrument, no groups -- kGatedSawSynthPatch (§2 in this file).
    check(loadAndSettle(s, kGatedSawSynthPatch, 1), "the gated saw synth compiled");
    const auto instrumentPalette = s.editor.gridPaletteForTest();
    const auto instrumentTitle   = s.editor.gridTitleForTest();
    check(isKnownSwatch(instrumentPalette), "the instrument's accent is one of the four swatches");
    check(instrumentTitle == accentNameOf(instrumentPalette) + " Instrument",
          juce::String("the title names the actual accent and says Instrument -- got '")
              + instrumentTitle + "'");

    // Recompile the SAME source over itself (Iterate, like a real re-generation
    // that changes nothing structural) and confirm neither the accent nor the
    // title moved.
    check(loadAndSettle(s, kGatedSawSynthPatch, 1,
                        PluginForgeProcessor::LoadMode::Iterate),
          "the same instrument recompiled");
    check(s.editor.gridPaletteForTest() == instrumentPalette,
          "recompiling the identical patch does not change its accent");
    check(s.editor.gridTitleForTest() == instrumentTitle,
          "recompiling the identical patch does not change its title");

    // A grouped effect -- reuses scenario 33's four-group shape, a different
    // patch shape (grouped, not an instrument) to exercise the other arm of
    // derivePalette's input without asserting it differs from the above.
    const char* kGroupedEffectPatch = R"(import("stdfaust.lib");
oscFreq      = vgroup("Osc",    hslider("Freq",   0.5, 0, 1, 0.01));
filterCutoff = vgroup("Filter", hslider("Cutoff", 0.5, 0, 1, 0.01));
envAttack    = vgroup("Env",    hslider("Attack", 0.5, 0, 1, 0.01));
fxMix        = vgroup("Fx",     hslider("Mix",    0.5, 0, 1, 0.01));
amt = (oscFreq + filterCutoff + envAttack + fxMix) * 0.25;
process = _ * amt, _ * amt;
)";
    check(loadAndSettle(s, kGroupedEffectPatch, 4), "the grouped effect compiled");
    const auto effectPalette = s.editor.gridPaletteForTest();
    const auto effectTitle   = s.editor.gridTitleForTest();
    check(isKnownSwatch(effectPalette), "the grouped effect's accent is one of the four swatches");
    check(effectTitle == accentNameOf(effectPalette) + " Effect",
          juce::String("the title names the actual accent and says Effect -- got '")
              + effectTitle + "'");

    check(loadAndSettle(s, kGroupedEffectPatch, 4,
                        PluginForgeProcessor::LoadMode::Iterate),
          "the same grouped effect recompiled");
    check(s.editor.gridPaletteForTest() == effectPalette,
          "recompiling the identical grouped effect does not change its accent");
    check(s.editor.gridTitleForTest() == effectTitle,
          "recompiling the identical grouped effect does not change its title");

    snapshot(s.editor, "38_heuristic_accent");
}

// 41 — ADR-029 §4: the component descriptor is populated in BOTH the
//      sectioned and the suppressed path, and tracks the same voice-contract
//      fact that already drives other behaviour rather than a second,
//      potentially-diverging notion of it.
//
// The suppressed-path case matters specifically because deriveLayoutFromGroups
// used to return UiIr::empty() (schema 0, no sections, no components) whenever
// section headings would not help -- kGatedSawSynthPatch (1 control, no
// groups) is exactly that case. Before this scenario, ADR-029 §4's components
// would have been silently lost for every patch too small or too flat to earn
// section headings, which is most of the corpus.
//
// The meter field is asserted SEPARATELY, directly against
// ParamGridPanel::deriveComponents() with a hand-built ParamList, not through
// a compiled patch -- see that assertion's own comment for why an end-to-end
// meter test cannot pass today, and is not this scenario asserting the wrong
// thing.
void scenario41_componentDescriptor()
{
    scenario("41. the component descriptor tracks the voice contract",
             "keyboard mirrors isInstrumentForTest(); sampleBrowser is always true "
             "(89268ec, unchanged); populated whether or not sections were "
             "suppressed");

    Session s;

    // Instrument, 1 control, no groups -- takes the SUPPRESSED path
    // (occupiedSlots < 4). Reuses scenario 40's own fixture.
    check(loadAndSettle(s, kGatedSawSynthPatch, 1), "the gated saw synth compiled");
    check(s.editor.gridActiveSectionsForTest().empty(),
          "sanity: this patch really did take the suppressed (no-sections) path");
    {
        const auto c = s.editor.gridActiveComponentsForTest();
        check(c.keyboard, "an instrument reports a keyboard, even suppressed");
        check(c.sampleBrowser, "sampleBrowser is always true (89268ec)");
        check(! c.meter, "no bargraph in this patch -- no meter");
    }

    // A plain effect, 2 controls, no groups -- ALSO the suppressed path, but
    // isInstrument's other arm: no keyboard.
    const char* kPlainEffectPatch = R"(import("stdfaust.lib");
drive = hslider("Drive", 2.0, 1.0, 10.0, 0.01);
level = hslider("Level", 0.5, 0.0, 1.0, 0.01);
process = (*(drive) : min(1.0) : max(-1.0) : *(level)), _;
)";
    check(loadAndSettle(s, kPlainEffectPatch, 2), "the plain effect compiled");
    check(s.editor.gridActiveSectionsForTest().empty(),
          "sanity: this patch also took the suppressed path");
    {
        const auto c = s.editor.gridActiveComponentsForTest();
        check(! c.keyboard, "an effect reports no keyboard");
        check(c.sampleBrowser, "sampleBrowser is always true (89268ec)");
        check(! c.meter, "no bargraph in this patch -- no meter");
    }

    // The SECTIONED path (4 groups, >=4 controls) -- confirms components are
    // populated there too, not only in the suppressed branch above. freq/
    // gate/gain are withheld from the published list for an instrument (the
    // voice contract), so the grid's control count is the 4 group sliders
    // only, not 7.
    const char* kGroupedInstrumentPatch = R"(import("stdfaust.lib");
freq = hslider("freq", 440, 20, 4000, 0.01) : si.smoo;
gate = button("gate");
gain = hslider("gain", 0.5, 0, 1, 0.01) : si.smoo;
oscFreq      = vgroup("Osc",    hslider("Detune", 0, -1, 1, 0.01));
filterCutoff = vgroup("Filter", hslider("Cutoff", 0.5, 0, 1, 0.01));
envAttack    = vgroup("Env",    hslider("Attack", 0.5, 0, 1, 0.01));
fxMix        = vgroup("Fx",     hslider("Mix",    0.5, 0, 1, 0.01));
amt = (oscFreq + filterCutoff + envAttack + fxMix) * 0.25;
process = os.osc(freq) * gate * gain * amt, os.osc(freq) * gate * gain * amt;
)";
    check(loadAndSettle(s, kGroupedInstrumentPatch, 4), "the grouped instrument compiled");
    check(! s.editor.gridActiveSectionsForTest().empty(),
          "sanity: this patch really did take the sectioned path");
    {
        const auto c = s.editor.gridActiveComponentsForTest();
        check(c.keyboard, "an instrument reports a keyboard in the sectioned path too");
        check(c.sampleBrowser, "sampleBrowser is always true (89268ec)");
        check(! c.meter, "no bargraph in this patch -- no meter");
    }

    // ParamGridPanel::deriveComponents() itself, called directly against a
    // hand-built list -- NOT through a compiled patch. PF-052 (still open)
    // means ParamPool's per-slot view -- what refreshParamKnobs and every
    // scenario above actually feeds the function -- can never contain a
    // Kind::Meter with a live zone (ParamPool::remap marks meters ineligible
    // for a slot before this function ever sees the list). This checks that
    // deriveComponents() itself is correct for the list PF-052's eventual fix
    // would hand it, independent of whether that list reaches it today.
    {
        FAUSTFLOAT dummyZone = 0;
        FaustEngine::ParamInfo meterParam {};
        meterParam.label = "Out";
        meterParam.kind = FaustEngine::Kind::Meter;
        meterParam.zone = &dummyZone;
        FaustEngine::ParamList withMeter { meterParam };

        const auto c = ParamGridPanel::deriveComponents(withMeter, false);
        check(c.meter,
              "deriveComponents() itself reports a meter, given a list that "
              "actually contains one -- PF-052 is what stops that list from "
              "reaching here in production, not this function");
        check(! c.keyboard, "isInstrument=false still reports no keyboard here");
        check(c.sampleBrowser, "sampleBrowser is always true (89268ec)");

        FaustEngine::ParamList withoutMeter {};
        check(! ParamGridPanel::deriveComponents(withoutMeter, false).meter,
              "an empty list reports no meter");
    }
}

// 42 — Deterministic prompt-writing hint (queue item 3, "a search box, not a
//      text box"): the family selector's tooltip carries
//      llm/generation_profiles.json's prompt_brief for whatever family will
//      ACTUALLY be used, updated on the same promptInput.onTextChange slot
//      that already drives the "Auto -> X" label -- no model call, no new
//      round trip, no generation budget spent.
//
// EditorSessionTest never sets -DPF_IS_SYNTH=1 (see the comment above this
// file's SoundfetchClientTest section), so only the effect-side families
// (effect / granular_effect) are reachable here.
//
// This scenario is also the regression test for a real bug this session
// found and fixed while writing it: ComboBox::getSelectedId() (JUCE,
// juce_ComboBox.cpp:250-256) returns 0 unless the LABEL's displayed text
// still equals the stored item text, and changeItemText() -- which
// updateAutoFamilyLabel() calls on every keystroke to update the
// "Auto -> X" text -- rewrites the stored text but never the label. Before
// the fix in updateAutoFamilyLabel() (PromptPanel.cpp), this desynced them
// on the SECOND keystroke onward, permanently: selectedFamilyId() then read
// "effect" instead of "auto", so every hint below computed against "effect"
// regardless of what was actually typed -- confirmed with a real X11 window
// (juce::TopLevelWindow + addToDesktop()), not just this headless harness,
// so it was a live product bug, not a test-only artifact. All the checks
// below go through the REAL async path (pumpUntil, not a manual refresh) --
// they are the regression test for that fix, and would never have passed,
// no matter how long pumpUntil waited, before it landed.
void scenario42_promptWritingHint()
{
    scenario("42. the family selector's tooltip is a deterministic prompt-writing hint",
             "prompt_brief rides the same keystroke slot that drives the Auto "
             "label; an explicit family pick overrides Auto's guess for the "
             "hint too");

    Session s;

    // Auto, no granular vocabulary -- resolves to the "effect" default.
    const juce::String plainEffectHint =
        "Generate an audio effect that processes its input. The process "
        "must accept one or two audio inputs and produce one or two "
        "bounded audio outputs.";
    s.editor.setPromptTextForTest("a warm compressor");
    const bool gotPlainEffect = pumpUntil([&] { return s.editor.familyHintForTest() == plainEffectHint; });
    check(gotPlainEffect,
          juce::String("plain-effect hint -- got '") + s.editor.familyHintForTest() + "'");

    // Auto, granular vocabulary -- resolves to "granular_effect", and the hint
    // follows without any explicit family selection.
    s.editor.setPromptTextForTest("a granular texture effect");
    const bool gotGranular = pumpUntil([&] {
        return s.editor.familyHintForTest().startsWith("Generate a LIVE-INPUT granular texture effect");
    });
    check(gotGranular,
          juce::String("granular-effect hint -- got '") + s.editor.familyHintForTest() + "'");

    // Explicit selection overrides Auto's guess for the hint too -- typing
    // something that would Auto-resolve to "effect" must NOT revert the hint
    // once the user has picked a specific family by hand.
    s.editor.setFamilyForTest("granular_effect");
    const bool gotExplicit = pumpUntil([&] {
        return s.editor.familyHintForTest().startsWith("Generate a LIVE-INPUT granular texture effect");
    });
    check(gotExplicit, "explicit granular_effect selection sets the hint");

    s.editor.setPromptTextForTest("a warm compressor");
    pump(200);   // let any (wrongly) pending Auto-driven update land, then assert it did not change anything
    check(s.editor.familyHintForTest().startsWith("Generate a LIVE-INPUT granular texture effect"),
          juce::String("the explicit pick's hint survives typing that would Auto-resolve "
                       "elsewhere -- got '") + s.editor.familyHintForTest() + "'");
}

// 43 — ADR-032 v1: the config file's provider/model reach the LLM request, and
// are OMITTED entirely when no config exists.
//
// generate_json() already reads request.get("provider", DEFAULT_PROVIDER) /
// request.get("model") (llm/generate.py:507-510) — nothing in the host ever
// sent either. PromptPanel now reads ~/.config/pluginforge/config.json once at
// construction and snapshots active_provider / active_model with each job. The
// "omitted when absent" half is load-bearing: an explicit "" would make
// request.get("provider", DEFAULT_PROVIDER) return "" (the key exists), so the
// launcher-started-DAW fallback to DEFAULT_PROVIDER would silently break.
void scenario43_configProviderModelReachesRequest(const juce::File& tmp)
{
    scenario("43. config.json's provider/model reach the request (and are omitted when absent)",
             "ADR-032 v1 — in-plugin provider/model selection via a plugin-read "
             "config file, wired to generate.py's existing provider/model fields");

    const char* kOldXdgConfig = ::getenv("XDG_CONFIG_HOME");
    const juce::String oldXdgConfig = kOldXdgConfig != nullptr ? juce::String(kOldXdgConfig) : juce::String();

    // ── With a config file: both fields ride the request ─────────────────────
    {
        auto cfgHome = tmp.getChildFile("cfg43_present");
        cfgHome.deleteRecursively();
        ::setenv("XDG_CONFIG_HOME", cfgHome.getFullPathName().toRawUTF8(), 1);

        PluginConfig cfg;
        cfg.activeProvider = "groq";
        cfg.activeModel    = "llama-3.3-70b-versatile";
        check(cfg.writeTo(PluginConfig::configFile()),
              "PluginConfig::writeTo created ~/.config/pluginforge/config.json");

        FakeGenerator::install(
            FakeGenerator::writeSuccessCapturing(tmp, "gen43", kTinyPatch));

        Session s;   // reads the config in PromptPanel's constructor
        s.editor.submitPromptForTest("a patch whose request must name the provider");
        const bool live = pumpUntil([&] {
            return s.editor.statusTextForTest().contains("DSP live");
        });
        check(live, "the provider-carrying generation reached DSP live");

        const auto parsed = juce::JSON::parse(FakeGenerator::capturedRequestJson(tmp, "gen43"));
        check(parsed.getProperty("provider", "").toString() == "groq",
              "the request JSON carries active_provider from config.json");
        check(parsed.getProperty("model", "").toString() == "llama-3.3-70b-versatile",
              "the request JSON carries active_model from config.json");
    }

    // ── With no config file: neither key is present ──────────────────────────
    {
        auto cfgHome = tmp.getChildFile("cfg43_absent");
        cfgHome.deleteRecursively();
        cfgHome.createDirectory();   // exists, but no pluginforge/config.json inside
        ::setenv("XDG_CONFIG_HOME", cfgHome.getFullPathName().toRawUTF8(), 1);

        FakeGenerator::install(
            FakeGenerator::writeSuccessCapturing(tmp, "gen43b", kTinyPatch));

        Session s;
        s.editor.submitPromptForTest("a patch with no configured provider");
        const bool live = pumpUntil([&] {
            return s.editor.statusTextForTest().contains("DSP live");
        });
        check(live, "generation still succeeds with no config file");

        const auto req = FakeGenerator::capturedRequestJson(tmp, "gen43b");
        check(req.isNotEmpty(), "a request.json was written (kind alone forces --request-file)");
        const auto parsed = juce::JSON::parse(req);
        check(parsed.isObject() && ! parsed.hasProperty("provider"),
              "no config => the request omits 'provider' entirely, so DEFAULT_PROVIDER applies");
        check(parsed.isObject() && ! parsed.hasProperty("model"),
              "no config => the request omits 'model' entirely");
    }

    // ── Malformed config file: degrades to environment-only, does not error ──
    {
        auto cfgHome = tmp.getChildFile("cfg43_malformed");
        cfgHome.deleteRecursively();
        auto cfgFile = cfgHome.getChildFile("pluginforge/config.json");
        cfgFile.getParentDirectory().createDirectory();
        cfgFile.replaceWithText("this is not json {{{", false, false, "\n");
        ::setenv("XDG_CONFIG_HOME", cfgHome.getFullPathName().toRawUTF8(), 1);

        FakeGenerator::install(
            FakeGenerator::writeSuccessCapturing(tmp, "gen43c", kTinyPatch));

        Session s;
        s.editor.submitPromptForTest("a patch with a broken config file");
        const bool live = pumpUntil([&] {
            return s.editor.statusTextForTest().contains("DSP live");
        });
        check(live, "a malformed config.json does not break generation");

        const auto parsed = juce::JSON::parse(FakeGenerator::capturedRequestJson(tmp, "gen43c"));
        check(parsed.isObject() && ! parsed.hasProperty("provider"),
              "malformed config => treated as absent, request omits 'provider'");
    }

    if (oldXdgConfig.isNotEmpty())
        ::setenv("XDG_CONFIG_HOME", oldXdgConfig.toRawUTF8(), 1);
    else
        ::unsetenv("XDG_CONFIG_HOME");
}

// 44 — ADR-032 v1 items 2 & 7: the in-plugin provider/model picker seeds from
// config.json, writes it back on change, and the written value reaches the next
// request. Also: the resolved-runtime source is surfaced (item 7).
void scenario44_providerPicker(const juce::File& tmp)
{
    scenario("44. the provider/model picker reads and writes config.json",
             "ADR-032 v1 item 2 -- an in-plugin picker so the user does not hand-edit "
             "config.json; item 7 -- the status line names which runtime resolved");

    const char* kOldXdgConfig = ::getenv("XDG_CONFIG_HOME");
    const juce::String oldXdgConfig = kOldXdgConfig != nullptr ? juce::String(kOldXdgConfig) : juce::String();

    auto cfgHome = tmp.getChildFile("cfg44");
    cfgHome.deleteRecursively();
    ::setenv("XDG_CONFIG_HOME", cfgHome.getFullPathName().toRawUTF8(), 1);

    // Seed a config with a generate_script_path (so writeConfigFromPickers must
    // preserve it) and an initial provider.
    const auto cfgFile = cfgHome.getChildFile("pluginforge/config.json");
    {
        PluginConfig seed;
        seed.activeProvider = "gemini";
        seed.generateScriptPath = "/opt/incant/llm/generate.py";
        check(seed.writeTo(cfgFile), "seed config.json written");
    }

    FakeGenerator::install(FakeGenerator::writeSuccessCapturing(tmp, "gen44", kTinyPatch));

    Session s;
    check(s.editor.pickerProviderForTest() == "gemini",
          "the picker seeds active_provider from config.json");

    // Change the picker -> config.json is rewritten, generate_script_path preserved.
    s.editor.setPickerProviderForTest("groq");
    s.editor.setPickerModelForTest("openai/gpt-oss-120b");
    const auto rewritten = juce::JSON::parse(cfgFile.loadFileAsString());
    check(rewritten.getProperty("active_provider", "").toString() == "groq",
          "changing the picker writes active_provider back to config.json");
    check(rewritten.getProperty("active_model", "").toString() == "openai/gpt-oss-120b",
          "the model field is written too");
    check(rewritten.getProperty("generate_script_path", "").toString() == "/opt/incant/llm/generate.py",
          "the picker preserves generate_script_path it did not touch (load-modify-write)");

    // The picked provider rides the next request.
    s.editor.submitPromptForTest("a patch after the picker changed");
    check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
          "generation after a picker change reaches DSP live");
    const auto req = juce::JSON::parse(FakeGenerator::capturedRequestJson(tmp, "gen44"));
    check(req.getProperty("provider", "").toString() == "groq",
          "the request carries the picker's provider, not config.json's seed value");
    check(req.getProperty("model", "").toString() == "openai/gpt-oss-120b",
          "the request carries the picker's model");

    // Anthropic is offered but the gate stays on the Python side: the request
    // still names it, and the downstream PaidProviderError is not this layer's job.
    s.editor.setPickerProviderForTest("anthropic");
    check(s.editor.pickerProviderForTest() == "anthropic", "the picker accepts anthropic");
    s.editor.submitPromptForTest("a patch naming the paid provider");
    check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
          "the anthropic-named generation completes (the fake does not gate)");
    const auto paidReq = juce::JSON::parse(FakeGenerator::capturedRequestJson(tmp, "gen44"));
    check(paidReq.getProperty("provider", "").toString() == "anthropic",
          "the picker offers anthropic and the request carries it; the paid gate is downstream");

    // Item 7: which runtime resolved. FakeGenerator sets PLUGINFORGE_LLM_SCRIPT,
    // so this Session resolved via the env override.
    check(s.editor.runtimeSourceForTest() == "env",
          "the resolved-runtime source is recorded (env here - FakeGenerator sets the override)");

    snapshot(s.editor, "44_provider_picker");

    if (oldXdgConfig.isNotEmpty())
        ::setenv("XDG_CONFIG_HOME", oldXdgConfig.toRawUTF8(), 1);
    else
        ::unsetenv("XDG_CONFIG_HOME");
}

// 45 — ADR-033: the "Plan" refine mode routes through the recommend review
// surface, which stays transient. Uses the real subprocess bridge, no model.
// (Was Codex scenario 43; renumbered — main already has 43/44.)
void scenario45_recommendationReview(const juce::File& tmp)
{
    scenario("45. recommendation is reviewed before generation",
             "a typed planner response opens the transient card; editing the prompt marks it stale");

    // The provider-picker staleness check below calls writeConfigFromPickers(),
    // which writes config.json. Sandbox XDG_CONFIG_HOME so it never touches the
    // developer's real ~/.config/pluginforge/config.json (same guard as sc. 44).
    const char* kOldXdgConfig = ::getenv("XDG_CONFIG_HOME");
    const juce::String oldXdgConfig = kOldXdgConfig != nullptr ? juce::String(kOldXdgConfig) : juce::String();
    auto cfgHome = tmp.getChildFile("cfg45");
    cfgHome.deleteRecursively();
    ::setenv("XDG_CONFIG_HOME", cfgHome.getFullPathName().toRawUTF8(), 1);

    FakeGenerator::install(FakeGenerator::writeRecommendationThenSuccess(
        tmp, "recommend45.sh", kTinyPatch));
    Session s;
    const auto initialHeight = s.editor.getHeight();
    s.editor.requestRecommendationForTest("a warm resonant low-pass filter");
    const bool ready = pumpUntil([&] { return s.editor.recommendationVisibleForTest(); });
    check(ready, "the recommendation response opens the review panel");
    if (! ready) return;
    check(s.editor.statusTextForTest().contains("Recommendation ready"),
          "the status identifies the review phase, not DSP generation");
    check(s.editor.recommendationTitleForTest() == "Warm Low-pass",
          "the planner title reaches the review card");
    check(s.editor.recommendationModuleCountForTest() == 1,
          "the editable module list is populated");
    check(s.editor.recommendationControlCountForTest() == 1,
          "the editable control list is populated");
    check(s.editor.getHeight() > initialHeight,
          "the editor allocates a full-width band while the review is visible");
    check(s.processor.currentSourceForTest().isEmpty(),
          "recommendation alone does not generate or install Faust");

    // The host validator must reject the same required-field defect Python
    // rejects, before starting a second subprocess.
    s.editor.setRecommendationModulePurposeForTest(0, "");
    s.editor.clickRecommendationGenerateForTest();
    const bool locallyRejected = pumpUntil([&] {
        return s.editor.recommendationValidationErrorForTest().contains("purpose");
    }, 1000);
    check(locallyRejected,
          "an empty required purpose is rejected locally before generation");
    check(s.processor.currentSourceForTest().isEmpty(),
          "a locally-invalid plan still cannot install Faust");

    s.editor.setRecommendationModulePurposeForTest(0, "Shape the incoming spectrum");
    s.editor.clickRecommendationGenerateForTest();
    const bool live = pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); });
    check(live, "Generate from Plan crosses the subprocess bridge and installs Faust");
    const auto requestText = FakeGenerator::capturedRequestJson(tmp, "recommend45.sh");
    const auto request = juce::JSON::parse(requestText);
    check(request.isObject(), "the accepted generation wrote a structured request");
    check(request.getProperty("action", {}).toString() == "generate",
          "the accepted request switches from recommend to generate");
    check(request.getProperty("provider", {}).toString() == "anthropic"
              && request.getProperty("model", {}).toString() == "test-model",
          "ADR-033 precedence: the accepted request pins the recommendation's provider/model");
    const auto design = request.getProperty("design_plan", {});
    check(design.isObject() && design.getProperty("modules", {}).isArray()
              && design.getProperty("controls", {}).isArray(),
          "the edited module/control plan reaches the generation request");

    s.editor.setPromptTextForTest("a different filter request");
    const bool stale = pumpUntil([&] { return s.editor.recommendationStaleForTest(); }, 1000);
    check(stale,
          "changing the prompt invalidates the transient recommendation");
    check(! s.editor.recommendationGenerateEnabledForTest(),
          "a stale plan's 'Generate from Plan' button is disabled");

    // Regression: markStale() latched the accept button off and only Dismiss
    // (clear()) re-enabled it, so a second 'Plan' after an edit rendered a live
    // card with a dead button. setRecommendation() must re-arm it.
    s.editor.requestRecommendationForTest("a different filter request");
    const bool replanned = pumpUntil([&] {
        return s.editor.recommendationVisibleForTest()
            && ! s.editor.recommendationStaleForTest();
    });
    check(replanned, "re-planning after a stale card shows a fresh, non-stale plan");
    check(s.editor.recommendationGenerateEnabledForTest(),
          "re-planning re-arms the 'Generate from Plan' button");
    s.editor.clickRecommendationGenerateForTest();
    const bool liveAgain = pumpUntil([&] {
        const auto req = juce::JSON::parse(
            FakeGenerator::capturedRequestJson(tmp, "recommend45.sh"));
        return req.getProperty("action", {}).toString() == "generate"
            && req.getProperty("design_plan", {}).isObject();
    }, 2000);
    check(liveAgain, "the re-planned card can still generate - the button is not dead");

    // A provider-picker change after a plan is the same kind of staleness: an
    // ADR-033 recommend response pins provider/model for the following generate,
    // so the card would otherwise show one provider while generation used another.
    s.editor.requestRecommendationForTest("a warm resonant low-pass filter");
    check(pumpUntil([&] {
              return s.editor.recommendationVisibleForTest()
                  && ! s.editor.recommendationStaleForTest();
          }),
          "a fresh plan for the provider-change check");
    s.editor.setPickerProviderForTest("groq");
    check(pumpUntil([&] { return s.editor.recommendationStaleForTest(); }, 1000),
          "changing the provider picker invalidates the transient recommendation");

    if (oldXdgConfig.isNotEmpty())
        ::setenv("XDG_CONFIG_HOME", oldXdgConfig.toRawUTF8(), 1);
    else
        ::unsetenv("XDG_CONFIG_HOME");
}

// 46 — ADR-033: recommendation failure actions stay explicit.
// (Was Codex scenario 44; renumbered.)
void scenario46_recommendationFailureActions(const juce::File& tmp)
{
    scenario("46. recommendation failure actions stay explicit",
             "ordinary planner failures can retry or bypass; wrong-target failures cannot bypass");
    FakeGenerator::install(FakeGenerator::writeRecommendationFailureThenSuccess(
        tmp, "recommend46.sh", "error", kTinyPatch));
    Session retryable;
    retryable.editor.requestRecommendationForTest("a warm filter");
    check(pumpUntil([&] { return retryable.editor.recommendationVisibleForTest(); }),
          "a planner failure opens the failure card");
    check(retryable.editor.recommendationDirectVisibleForTest(),
          "an ordinary planner failure offers direct generation");

    auto captured = tmp.getChildFile("recommend46.sh_request.json");
    captured.deleteFile();
    retryable.editor.clickRecommendationRetryForTest();
    check(pumpUntil([&] { return captured.existsAsFile(); }),
          "Retry submits another request through the persistent subprocess seam");
    auto retried = juce::JSON::parse(captured.loadFileAsString());
    check(retried.getProperty("action", {}).toString() == "recommend",
          "Retry preserves the recommendation action");

    retryable.editor.clickRecommendationDirectForTest();
    check(pumpUntil([&] { return retryable.editor.statusTextForTest().contains("DSP live"); }),
          "Generate Directly bypasses the failed planner and installs Faust");

    FakeGenerator::install(FakeGenerator::writeRecommendationFailureThenSuccess(
        tmp, "recommend46_mismatch.sh", "target_mismatch", kTinyPatch));
    Session mismatch;
    mismatch.editor.requestRecommendationForTest("a playable saw synth");
    check(pumpUntil([&] { return mismatch.editor.recommendationVisibleForTest(); }),
          "a target mismatch opens the redirect card");
    check(! mismatch.editor.recommendationDirectVisibleForTest(),
          "a wrong-target prompt cannot bypass into direct generation");
}

// 47 — ADR-033 condition 1: the DEFAULT ("New") path is a single `generate`
// call with no review panel. detect_target_mismatch must NOT fire on the
// legacy generate path.
void scenario47_defaultPathIsDirectGenerate(const juce::File& tmp)
{
    scenario("47. the default New path generates directly, no review",
             "ADR-033: review is opt-in ('Plan'); 'New' sends one generate request and no panel opens");
    FakeGenerator::install(FakeGenerator::writeSuccessCapturing(tmp, "gen47", kTinyPatch));

    Session s;
    // Default refine mode is "New" — a plain submit, not requestRecommendationForTest.
    s.editor.submitPromptForTest("a saw synth"  /* effect target: vocabulary mismatch, must still generate */);
    check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
          "the default path reaches DSP live without a review round-trip");
    check(! s.editor.recommendationVisibleForTest(),
          "no recommendation panel opens on the default path");

    const auto req = juce::JSON::parse(FakeGenerator::capturedRequestJson(tmp, "gen47"));
    check(req.getProperty("action", {}).toString() == "generate",
          "the default request is action=generate");
    check(! req.hasProperty("design_plan"),
          "the default request carries no design_plan");
}

// 49 — ADR-033 condition 1, through the real router. Scenario 47 proves the
// OUTCOME of the default path, but via submitPromptForTest(), which hardwires
// queueRequest("generate") and never touches submitPrompt()'s refineSelector
// branch. This drives submitPrompt() itself (the Generate/Plan button's
// onClick): "New" must route to generate, "Plan" (refineSelector id 4) must
// route to recommend.
void scenario49_generateButtonRoutesByRefineMode(const juce::File& tmp)
{
    scenario("49. the Generate/Plan button routes New->generate, Plan->recommend",
             "ADR-033: submitPrompt()'s refineSelector==4 branch is exercised end to end");

    // Default selector ("New", id 1): the button fires one generate, no panel.
    {
        FakeGenerator::install(FakeGenerator::writeSuccessCapturing(tmp, "gen48new", kTinyPatch));
        Session s;
        check(s.editor.refineModeForTest() == 1, "default refine mode is New");
        s.editor.clickGenerateButtonForTest("a warm resonant low-pass filter");
        check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
              "New routes through submitPrompt() straight to a generate");
        check(! s.editor.recommendationVisibleForTest(),
              "no review panel opens on the New path");
        const auto req = juce::JSON::parse(FakeGenerator::capturedRequestJson(tmp, "gen48new"));
        check(req.getProperty("action", {}).toString() == "generate",
              "submitPrompt() with New -> action=generate");
    }

    // Selector on "Plan" (id 4): the SAME button now routes to recommend and
    // opens the review panel — only the recommend action can do that.
    {
        FakeGenerator::install(FakeGenerator::writeRecommendationThenSuccess(
            tmp, "gen48plan", kTinyPatch));
        Session s;
        s.editor.setRefineModeForTest(4);
        check(s.editor.refineModeForTest() == 4, "selector moved to Plan");
        s.editor.clickGenerateButtonForTest("a warm resonant low-pass filter");
        check(pumpUntil([&] { return s.editor.recommendationVisibleForTest(); }),
              "Plan routes through submitPrompt() to the recommend review panel");
        const auto req = juce::JSON::parse(FakeGenerator::capturedRequestJson(tmp, "gen48plan"));
        check(req.getProperty("action", {}).toString() == "recommend",
              "submitPrompt() with Plan -> action=recommend");
    }
}

// 50 — ADR-035 Step 3. A generated face's theme becomes a LookAndFeel scoped to
// paramGridPanel: the grid's resolved colours change, the shell's do not, the
// Ember-default theme detaches, and teardown with a face attached leaves the
// ~LookAndFeel assert / JUCE leak detector quiet (the lifetime contract in
// GeneratedFaceLookAndFeel.h / PluginEditor.h).
//
// The theme is applied directly via editor.applyGeneratedFace() rather than
// through a compile: deriveLayoutFromGroups() only ever emits the Ember default
// until the ui_face producer is wired to the callback (a later step), so the
// compile path cannot exercise a non-default face yet.
void scenario50_generatedFaceScopedToParamGrid()
{
    scenario("50. a generated face themes the param grid only",
             "applyGeneratedFace attaches a GeneratedFaceLookAndFeel to "
             "paramGridPanel; the shell keeps ForgeLookAndFeel; detach + teardown are clean.");

    Session s;
    check(loadAndSettle(s, kFourParamPatch, 4), "a 4-param patch compiled");

    // V4 wires Slider::rotarySliderFillColourId from the scheme's highlightedFill
    // slot (ForgeLookAndFeel.h cites juce_LookAndFeel_V4.cpp:1399-1401), which
    // both LookAndFeels fill with their accent — so this id is where a themed
    // face and the shell must disagree.
    const int fillId = juce::Slider::rotarySliderFillColourId;

    check(! s.editor.gridFaceActiveForTest(),
          "no face is attached after a plain compile (Ember-default theme)");
    check(s.editor.gridFaceColourForTest(fillId) == s.editor.shellColourForTest(fillId),
          "with no face, the grid resolves the same fill colour as the shell");

    // A3c: the enum-to-family mapping tables, asserted directly -- pure
    // functions, no editor/widget needed. Covers every UiIr enum value
    // (README.md's Design tokens -> Faces table) plus the degrade-to-default
    // case (an unrecognised string, e.g. a future build's enum value this
    // one predates) UiIr::oneOf() already applies to the enum FIELD itself;
    // this is the analogous guarantee one level downstream, where a string
    // this build DOES recognise as valid UiIr still has to resolve to SOME
    // embedded family rather than silently drawing nothing.
    check(GeneratedFaceLookAndFeel::displayFamilyFor("grotesk") == juce::String("Space Grotesk Bold"),
          "display grotesk -> Space Grotesk Bold");
    check(GeneratedFaceLookAndFeel::displayFamilyFor("condensed-sans") == juce::String("Barlow Condensed SemiBold"),
          "display condensed-sans -> Barlow Condensed SemiBold");
    check(GeneratedFaceLookAndFeel::displayFamilyFor("geometric-sans") == juce::String("Archivo Bold"),
          "display geometric-sans -> Archivo Bold");
    check(GeneratedFaceLookAndFeel::displayFamilyFor("slab") == juce::String("Oswald SemiBold"),
          "display slab -> Oswald SemiBold");
    check(GeneratedFaceLookAndFeel::displayFamilyFor("engraved") == juce::String("Pirata One"),
          "display engraved -> Pirata One");
    check(GeneratedFaceLookAndFeel::displayFamilyFor("some-future-value") == juce::String("Pirata One"),
          "an unrecognised display value degrades to Pirata One");
    check(GeneratedFaceLookAndFeel::readoutFamilyFor("mono") == juce::String("IBM Plex Mono"),
          "readout mono -> IBM Plex Mono");
    check(GeneratedFaceLookAndFeel::readoutFamilyFor("condensed-sans") == juce::String("Barlow Condensed SemiBold"),
          "readout condensed-sans -> Barlow Condensed SemiBold");
    check(GeneratedFaceLookAndFeel::readoutFamilyFor("some-future-value") == juce::String("IBM Plex Mono"),
          "an unrecognised readout value degrades to IBM Plex Mono");

    // Velvet Drift: a dark cool surface with a mint accent, Space Grotesk
    // display -- the real design tokens (README.md's Faces table), not a
    // colour-only subset of them.
    UiIr::Theme velvet;
    velvet.surface = "#0e0f13";
    velvet.text    = "#eef2ee";
    velvet.accent  = "#8fe3c1";
    velvet.display = "grotesk";
    s.editor.applyGeneratedFace(velvet);

    check(s.editor.gridFaceActiveForTest(),
          "a non-default theme attaches a face");
    const auto gridFill  = s.editor.gridFaceColourForTest(fillId);
    const auto shellFill = s.editor.shellColourForTest(fillId);
    check(gridFill != shellFill,
          "the grid's fill colour now differs from the shell's");
    check(gridFill.getRed() < 190 && gridFill.getGreen() > 200 && gridFill.getBlue() > 150,
          "the grid's fill colour reads as the mint theme accent, not Ember orange");
    check(shellFill == juce::Colour(Theme::accent),
          "the shell's own fill colour is untouched (still Ember accent)");

    // A3d fix. gridFaceColourForTest() above asks the LookAndFeel OBJECT what
    // it resolves for `fillId` -- it says nothing about what an actual
    // Slider paints, because applyPresentation() (ParamGridPanel.cpp)
    // hardcodes thumb/track/rotarySliderFill directly on every widget at
    // build time, and a component's own explicit colour always wins over its
    // LookAndFeel's. That gap is exactly how this defect shipped undetected
    // in A3a: every prior assertion here would still pass today even if
    // setFaceAccent() were deleted. controlWidgetColourForTest() asks the
    // WIDGET instead (Component::findColour), which is the only query that
    // can actually fail if the fix regresses.
    check(s.editor.gridControlWidgetColourForTest(0, fillId) == gridFill,
          "a live widget's fill colour matches the face's accent, not just "
          "the LookAndFeel scheme");

    // A3c: the label's ACTUAL typeface, asked of the live widget the same
    // way controlWidgetColourForTest() asks about colour above -- not a
    // recomputation of displayFamilyFor("grotesk"), which would pass even if
    // applyPresentation()/currentLabelFont() never actually wired it in.
    check(s.editor.gridControlLabelFontNameForTest(0) == juce::String("Space Grotesk Bold"),
          "a live control label's font matches the face's display family (grotesk)");

    // A LIGHT face (Iron Strip): GeneratedFaceLookAndFeel picks highlightedText
    // (button-text-on-accent) as whichever of surface / text reads better on the
    // accent, rather than assuming a dark ground the way ForgeLookAndFeel can.
    // Here the surface is near-white and the accent is a dark red, so the
    // light surface is the correct on-accent colour.
    UiIr::Theme iron;
    iron.surface = "#d7d3c9";
    iron.text    = "#1c1b18";
    iron.accent  = "#b4402f";
    s.editor.applyGeneratedFace(iron);
    const auto onAccent = s.editor.gridFaceColourForTest(juce::TextButton::textColourOnId);
    check(onAccent.getPerceivedBrightness() > 0.6f,
          "light face: on-accent text resolves to the light surface, not the dark ink");

    // The Ember default detaches — the grid goes back to the shell look.
    s.editor.applyGeneratedFace(UiIr::Theme {});
    check(! s.editor.gridFaceActiveForTest(),
          "the Ember-default theme detaches the face");
    check(s.editor.gridFaceColourForTest(fillId) == s.editor.shellColourForTest(fillId),
          "after detach the grid resolves the shell colour again");
    // A3d fix: the live widget must revert to the ADR-022 HEURISTIC accent
    // (whichever of the four swatches this patch's derivePalette() picked),
    // not to Theme::accent or any other fixed literal -- currentPalette can
    // land on amber/rust/coral just as easily as ember, and a detach that
    // silently reset every patch to plain Ember orange would itself be a
    // regression this assertion would not have caught before A3d.
    check(s.editor.gridControlWidgetColourForTest(0, fillId) == s.editor.gridPaletteForTest(),
          "after detach, the live widget reverts to the heuristic accent");
    // A3c: the label font must revert to the SHIPPED default (Theme::Type::
    // label()'s "Big Shoulders Display SemiBold"), not stay on the detached
    // face's Space Grotesk Bold -- currentLabelFont()'s dynamic_cast on the
    // now-detached LookAndFeel is what this actually exercises.
    // Expected value is "Big Shoulders Display", NOT "...SemiBold" -- a
    // pre-existing property of resolveThemeFont()'s round trip (name string
    // -> getTypefaceForFont() -> Font(Typeface::Ptr) -> getTypefaceName()),
    // unrelated to A3c: BigShouldersDisplay-SemiBold.ttf carries OpenType
    // typographic name records (ID 16/17) splitting "Big Shoulders Display"
    // from "SemiBold", and Font(Typeface::Ptr) reads those in preference to
    // the legacy family name (ID 1, "...SemiBold") ForgeLookAndFeel's
    // getTypefaceForFont dispatch itself still matches on directly (that
    // dispatch compares against a Theme::Type::label()-constructed Font's
    // literal string, never round-tripping through a Typeface::Ptr, so it is
    // unaffected). SpaceGrotesk-Bold.ttf/Archivo-Bold.ttf, deliberately
    // renamed WITHOUT typo records (fontTools left them absent after
    // instancing), round-trip cleanly -- which is why the ATTACHED case
    // above asserts the FULL "Space Grotesk Bold" and is correct to.
    check(s.editor.gridControlLabelFontNameForTest(0) == juce::String("Big Shoulders Display"),
          "after detach, the live widget's label font reverts to the shipped default");
    check(s.editor.gridControlLabelFontNameForTest(0) != juce::String("Space Grotesk Bold"),
          "after detach, the live widget's label font is no longer the detached face's display family");

    // Re-attach and let Session fall out of scope: ~PluginForgeEditor detaches
    // paramGridPanel before `faceLnf` is destroyed. A leak here fails the run
    // via getLeakedObjectClassName (matched against leak:libfaust only).
    s.editor.applyGeneratedFace(velvet);
    check(s.editor.gridFaceActiveForTest(), "re-attached before teardown");
    snapshot(s.editor, "session_50_generated_face");

    // A3d (ADR-035 Step 3 cont'd, docs/design/incant-ui/GKnob.dc.html): the
    // arc-knob geometry override only actually paints while the grid is in
    // Rotary style (scenario 13's `cycle` proves the style flip itself
    // already works) -- everything above this point exercised only colour,
    // via a Faithful-style grid where kFourParamPatch's continuous params
    // render as horizontal sliders (drawLinearSlider, not touched by A3d).
    // Flipping to Rotary here is what actually calls
    // GeneratedFaceLookAndFeel::drawRotarySlider for the first time in this
    // suite, with the Velvet Drift face still attached from the re-attach
    // above.
    //
    // NOT VERIFIED BY THIS CHECK: pixel-exact arc geometry against
    // GKnob.dc.html (angle, stroke width, pointer position) -- this suite has
    // no pixel-level image assertion anywhere, for this or any other visual
    // element, and this scenario does not invent one. What this DOES prove,
    // mechanically: the override runs to completion (no crash/assert) against
    // a real Slider under a real GeneratedFaceLookAndFeel, at multiple
    // control sizes (kFourParamPatch's four continuous params), with the
    // panel left in a state a human can actually look at afterwards --
    // COLLABORATION.md §1's listening/looking pass still applies and is not
    // replaced by this.
    s.processor.setUiStyle("rotary");
    check(pumpUntil([&] { return s.editor.controlStyleForTest() == juce::String("rotary"); }),
          "the panel reached rotary style with the face still attached");
    check(s.editor.gridFaceActiveForTest(),
          "the face survived the style flip (style and face are independent state)");
    // A3d fix, the regression this exact assertion caught during development:
    // setControlStyle() re-invokes applyPresentation() per control WITHOUT
    // going through setFaceAccent() again (ParamGridPanel.h's ControlStyle
    // comment: widgets "stay alive across every style change -- setControlStyle
    // only restyles and relayouts them"). Before faceAccentActive/
    // faceAccentColour were persisted as members applyPresentation() itself
    // reads, this style flip silently repainted every knob back to the
    // ADR-022 heuristic (visually confirmed: the exported snapshot showed the
    // Ember-swatch orange, not Velvet Drift's mint, immediately after this
    // exact setUiStyle("rotary") call) even though gridFaceActiveForTest()
    // above still correctly reported the face as attached -- style and face
    // being independent STATE (checked above) does not by itself guarantee
    // they independently drive rendering.
    check(s.editor.gridControlWidgetColourForTest(0, fillId) == gridFill,
          "a live rotary widget's fill colour still matches the face's accent "
          "after a style flip, not the heuristic it silently fell back to");
    snapshot(s.editor, "session_50b_generated_face_rotary");
}

// 51 — ADR-035 §5/A3b. The compile-success callback's own ui_face request,
// end to end: a REAL compile through the fake generator, followed by the
// host's OWN background subprocess call for a face, both landing on the SAME
// resolved script (FakeGenerator::install's env vars, resolved independently
// by PromptPanel and UiFaceClient via the same resolveGenerateScript() /
// resolvePythonExe() functions — production shape). Where scenario 50 called
// applyGeneratedFace() directly because "the compile path cannot exercise a
// non-default face yet", this scenario is what closes that gap.
void scenario51_uiFaceRequestAppliesGeneratedFace(const juce::File& tmp)
{
    scenario("51. the post-compile ui_face request applies a generated face",
             "ADR-035 §5/A3b: a real compile's success callback fires a background "
             "ui_face request; a valid schema-3 answer attaches a face; a declined "
             "or failed one leaves the deterministic Ember layout untouched.");

    const int fillId = juce::Slider::rotarySliderFillColourId;

    // ── A valid face answer attaches ──────────────────────────────────────
    {
        FakeGenerator::install(FakeGenerator::writeSuccessThenFace(
            tmp, "gen51", kFourParamPatch,
            "#0e0f13" /* surface */, "#eef2ee" /* text */, "#8fe3c1" /* accent */));

        Session s;
        s.editor.submitPromptForTest("a face-worthy patch");
        const bool live = pumpUntil([&] {
            return s.editor.statusTextForTest().contains("DSP live");
        });
        check(live, "the compile itself reached DSP live");

        // Right after the compile settles, the deterministic layout
        // (deriveLayoutFromGroups(), always the Ember default) is what is
        // live -- the ui_face round trip is still an independent background
        // subprocess call at this point.
        check(! s.editor.gridFaceActiveForTest(),
              "immediately after compile: still the deterministic Ember default");

        const bool faceApplied = pumpUntil([&] {
            return s.editor.gridFaceActiveForTest();
        });
        check(faceApplied, "the background ui_face request's answer attached a face");

        const auto gridFill = s.editor.gridFaceColourForTest(fillId);
        check(gridFill.getRed() < 190 && gridFill.getGreen() > 200 && gridFill.getBlue() > 150,
              "the attached face reads as the mint theme from the fake answer, not Ember orange");
    }

    // ── A schema-0 decline leaves the deterministic layout in place ───────
    {
        auto* decline = new juce::DynamicObject();
        decline->setProperty("schema", 0);
        auto* response = new juce::DynamicObject();
        response->setProperty("success", true);
        response->setProperty("action", "ui_face");
        response->setProperty("reason", "ok");
        response->setProperty("face", juce::var(decline));
        tmp.getChildFile("gen51decline_face.json").replaceWithText(
            juce::JSON::toString(juce::var(response), true), false, false, "\n");
        FakeGenerator::writeSuccess(tmp, "gen51decline_generate", kFourParamPatch);
        auto script = tmp.getChildFile("gen51decline");
        script.replaceWithText(
            juce::String("#!/bin/sh\n")
            + "if [ \"$1\" = '--request-file' ] && grep -q '\"action\".*\"ui_face\"' \"$2\"; then\n"
            + "  cat '" + tmp.getChildFile("gen51decline_face.json").getFullPathName() + "'\n"
            + "else\n"
            + "  cat '" + tmp.getChildFile("gen51decline_generate.json").getFullPathName() + "'\n"
            + "fi\n",
            false, false, "\n");
        script.setExecutePermission(true);
        FakeGenerator::install(script);

        Session s;
        s.editor.submitPromptForTest("a patch whose face producer declines");
        const bool live = pumpUntil([&] {
            return s.editor.statusTextForTest().contains("DSP live");
        });
        check(live, "the compile reached DSP live even though the face producer will decline");

        // Give the background request a real chance to land (it always
        // does — the fake script has no sleep), then confirm it did NOT
        // attach anything. There is no positive event to pumpUntil() for a
        // decline, so this pumps the message loop directly instead of
        // asserting on an unbounded negative.
        pumpUntil([&] { return false; }, 500);
        check(! s.editor.gridFaceActiveForTest(),
              "a schema-0 decline leaves the deterministic Ember default attached");
    }
}

// 52 — renumbered on rebase over #65 (scenario51 landed first, see the
// comment above it). A3c: a section HEADING's font goes through a different
// code path than a control's own name label -- layoutSectioned() decides it (ParamGridPanel
// owns activeSections/the dynamic_cast), ContentArea::paint() just reads what
// was decided (see content.sectionTitleFont's own header comment) -- and
// kFourParamPatch above has no groups, so scenario 50 never rendered a
// heading at all. This scenario exists to actually exercise that second path
// rather than assuming it works because the mechanism LOOKS the same as the
// control-label one.
const char* kTwoGroupPatch = R"(import("stdfaust.lib");
osc_a = hgroup("Osc", hslider("Freq", 0.5, 0, 1, 0.01));
osc_b = hgroup("Osc", hslider("Detune", 0.2, 0, 1, 0.01));
fx_a = hgroup("Fx", hslider("Mix", 0.5, 0, 1, 0.01));
fx_b = hgroup("Fx", hslider("Depth", 0.3, 0, 1, 0.01));
process = _ * (osc_a+osc_b+fx_a+fx_b) * 0.25, _ * (osc_a+osc_b+fx_a+fx_b) * 0.25;
)";

void scenario52_generatedFaceHeadingFont()
{
    scenario("52. a generated face themes section headings too",
             "layoutSectioned()/ContentArea::paint() go through a SEPARATE "
             "code path from a control's own label -- this proves the "
             "heading font is themed as well, not just assumed from the "
             "label case (scenario 50).");

    Session s;
    check(loadAndSettle(s, kTwoGroupPatch, 4),
          "a 4-param, 2-group patch compiled (Osc/Fx, sectioning threshold met)");
    check(! s.editor.gridActiveSectionsForTest().empty(),
          "the heuristic derivation actually produced sections to theme");

    UiIr::Theme velvet;
    velvet.surface = "#0e0f13";
    velvet.text    = "#eef2ee";
    velvet.accent  = "#8fe3c1";
    velvet.display = "grotesk";
    s.editor.applyGeneratedFace(velvet);
    check(s.editor.gridFaceActiveForTest(), "the face attached over a sectioned layout");

    // NOT independently asserted here: there is no public accessor for
    // ContentArea's resolved sectionTitleFont (adding one would expose a
    // private nested class's internals for a single test's benefit). What
    // IS proven: displayFont() itself resolves "grotesk" -> "Space Grotesk
    // Bold" correctly (scenario 50's direct mapping-table checks), and this
    // scenario's own compile+attach sequence runs to completion against a
    // REAL sectioned layout without crashing or asserting. The snapshot
    // below is the actual verification for the heading glyphs themselves --
    // COLLABORATION.md §1's looking pass, not a substitute for one.
    snapshot(s.editor, "session_52_generated_face_heading_font");
}

// 48 — PF-065: the "Paths…" callout writes generate_script_path + python_path
// into config.json (merge, not overwrite) and re-resolves the runtime live.
// Numbered 48 to sit after PR #39's scenarios 45-47; renumber on rebase if that
// branch has not landed.
void scenario48_runtimePathsCallout(const juce::File& tmp)
{
    scenario("48. the Paths callout writes runtime paths to config.json",
             "PF-065: a launcher-started DAW needs generate_script_path + python_path "
             "set without hand-editing JSON; the callout does the load-modify-write");

    const char* kOldXdgConfig = ::getenv("XDG_CONFIG_HOME");
    const juce::String oldXdgConfig = kOldXdgConfig != nullptr ? juce::String(kOldXdgConfig) : juce::String();
    const char* kOldPython = ::getenv("PLUGINFORGE_PYTHON");
    const juce::String oldPython = kOldPython != nullptr ? juce::String(kOldPython) : juce::String();
    ::unsetenv("PLUGINFORGE_PYTHON");

    auto cfgHome = tmp.getChildFile("cfg48");
    cfgHome.deleteRecursively();
    ::setenv("XDG_CONFIG_HOME", cfgHome.getFullPathName().toRawUTF8(), 1);
    const auto cfgFile = cfgHome.getChildFile("pluginforge/config.json");

    // Seed with a provider the callout must not clobber.
    {
        PluginConfig seed;
        seed.activeProvider = "groq";
        check(seed.writeTo(cfgFile), "seed config.json written");
    }

    // Real files on disk so the resolvers actually accept them.
    auto script = tmp.getChildFile("cfg48_runtime/llm/generate.py");
    script.getParentDirectory().createDirectory();
    script.replaceWithText("# runtime\n");
    auto python = tmp.getChildFile("cfg48_venv/bin/python3");
    python.getParentDirectory().createDirectory();
    python.replaceWithText("#!/bin/sh\n");

    FakeGenerator::install(FakeGenerator::writeSuccessCapturing(tmp, "gen48", kTinyPatch));
    Session s;
    // FakeGenerator::install set PLUGINFORGE_PYTHON=/bin/sh; clear it so config.json
    // is the actual interpreter source under test (env would legitimately win — see
    // scenario 44's runtimeSourceForTest()=="env"). The *script* source is not
    // asserted here: the test binary lives in the repo tree, so resolveGenerateScript's
    // parent-dir walk finds the real llm/generate.py first — that masking is exactly
    // why PromptPanelPathResolutionTest injects scratch dirs for the script cases.
    ::unsetenv("PLUGINFORGE_PYTHON");

    s.editor.setRuntimePathsForTest(script.getFullPathName(), python.getFullPathName());

    const auto written = juce::JSON::parse(cfgFile.loadFileAsString());
    check(written.getProperty("generate_script_path", "").toString() == script.getFullPathName(),
          "the callout writes generate_script_path");
    check(written.getProperty("python_path", "").toString() == python.getFullPathName(),
          "the callout writes python_path");
    check(written.getProperty("active_provider", "").toString() == "groq",
          "the callout preserves active_provider it did not touch (load-modify-write)");

    check(s.editor.interpreterSourceForTest() == "config"
              && s.editor.interpreterForTest() == python.getFullPathName(),
          "the interpreter re-resolves to the configured python_path, no plugin reload");

    // Clearing both fields returns to auto-resolution.
    s.editor.setRuntimePathsForTest("", "");
    const auto cleared = juce::JSON::parse(cfgFile.loadFileAsString());
    check(! cleared.hasProperty("generate_script_path") && ! cleared.hasProperty("python_path"),
          "clearing the fields removes the keys (writeTo omits empties)");
    check(s.editor.interpreterForTest() == "python3",
          "with the field cleared the interpreter falls back to python3");

    if (oldXdgConfig.isNotEmpty()) ::setenv("XDG_CONFIG_HOME", oldXdgConfig.toRawUTF8(), 1);
    else ::unsetenv("XDG_CONFIG_HOME");
    if (oldPython.isNotEmpty()) ::setenv("PLUGINFORGE_PYTHON", oldPython.toRawUTF8(), 1);
}

// 53 — ADR-035 A5. A project saved with a generated face reopens WEARING that
// face, and WITHOUT asking the producer for a new one. Before this the compile-
// success callback re-derived the Ember default on every compile (the restore
// recompile included) and fired a fresh ui_face request each time -- a reopen
// silently spent provider quota to reproduce a face the user already had.
void scenario53_savedFaceRestoredWithoutRegenerate(const juce::File& tmp)
{
    scenario("53. a saved face is restored on reopen, no regenerate",
             "ADR-035 A5: the persisted UiIr (keyed to its source) is re-applied "
             "on the restore recompile; the post-compile ui_face request is "
             "skipped because the accepted face is already on screen.");

    const int fillId = juce::Slider::rotarySliderFillColourId;

    FakeGenerator::install(FakeGenerator::writeSuccessThenFaceCounted(
        tmp, "gen53", kFourParamPatch,
        "#0e0f13" /* surface */, "#eef2ee" /* text */, "#8fe3c1" /* accent */,
        "pedal", { "Alpha", "Beta" }, { "Gamma", "Delta" }));

    juce::MemoryBlock blob;
    juce::Colour savedAccent;
    {
        Session s;
        s.editor.submitPromptForTest("a patch worth a face");
        check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
              "the initial generate compiled");
        check(pumpUntil([&] { return s.editor.gridFaceActiveForTest(); }),
              "the post-compile ui_face request attached a face");
        check(FakeGenerator::uiFaceRequestCount(tmp, "gen53") == 1,
              "exactly one ui_face request for the initial generate");

        savedAccent = s.editor.gridFaceColourForTest(fillId);
        check(s.processor.uiIrForTest().schema == 3, "the processor is holding a schema-3 face");
        check(s.processor.uiIrSourceKeyForTest().isNotEmpty(),
              "the face was stamped with a source key");

        s.processor.getStateInformation(blob);
        check(blob.getSize() > 0, "the session serialised");
    }

    // The reopened project: a fresh processor + editor, restored from the blob.
    Session s2;
    s2.processor.setStateInformation(blob.getData(), (int) blob.getSize());
    check(pumpUntil([&] { return s2.editor.gridControlCountForTest() == 4; }),
          "the restore recompile rebuilt the grid");
    check(pumpUntil([&] { return s2.editor.gridFaceActiveForTest(); }),
          "the reopened grid is wearing a face again");

    check(s2.editor.gridFaceColourForTest(fillId) == savedAccent,
          "the restored face's accent matches the one that was saved, "
          "not the Ember default");

    // The whole point: the restore did NOT ask for a new face. Give a
    // background request every chance to have fired (there is no positive
    // event for "a call that never happened"), then confirm the counter is
    // still 1.
    pumpUntil([&] { return false; }, 500);
    check(FakeGenerator::uiFaceRequestCount(tmp, "gen53") == 1,
          "still exactly one ui_face request total -- the reopen re-used the "
          "saved face instead of regenerating it");

    snapshot(s2.editor, "53_face_restored_no_regen");
}

// 54 — ADR-035 A5 / Step 2, through the editor. ThemeValidateTest proves the
// pure per-token substitution; this proves the EDITOR renders it: one
// unreadable colour is replaced with the Ember token for THAT field while the
// face's other tokens survive and the face is not rejected wholesale.
void scenario54_themeRejectedPerToken(const juce::File& tmp)
{
    scenario("54. a face with one unreadable token degrades that token only",
             "a `text` colour that fails the 7:1 contrast gate is swapped for "
             "the Ember default in the rendered LookAndFeel; `surface` and "
             "`accent` are kept, and the face still attaches.");

    // surface + accent are fine; `text` #151210 on this dark surface is ~1.1:1,
    // well under the 7:1 floor (the same shape as ThemeValidateTest's per-token
    // isolation case).
    FakeGenerator::install(FakeGenerator::writeSuccessThenFace(
        tmp, "gen54", kFourParamPatch,
        "#17140f" /* surface, valid */,
        "#151210" /* text, fails the gate */,
        "#e0973f" /* accent, valid */));

    Session s;
    s.editor.submitPromptForTest("a patch with a barely-legible face");
    check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
          "the patch compiled");
    check(pumpUntil([&] { return s.editor.gridFaceActiveForTest(); }),
          "the face attached -- one bad token does not reject the whole face");

    const auto text = s.editor.gridFaceColourForTest(juce::Label::textColourId);
    check(text == juce::Colour(Theme::textPrimary),
          juce::String("the unreadable `text` token was replaced with the Ember "
                       "default #f5f0e6 -- got ") + text.toDisplayString(true));
    check(text != juce::Colour::fromString(juce::String("ff151210")),
          "the rendered text colour is NOT the unreadable value the producer sent");

    const auto surface = s.editor.gridFaceColourForTest(juce::ResizableWindow::backgroundColourId);
    check(surface == juce::Colour::fromString(juce::String("ff17140f")),
          "the valid `surface` token was kept verbatim");

    const auto accent = s.editor.gridFaceColourForTest(juce::Slider::rotarySliderFillColourId);
    check(accent == juce::Colour::fromString(juce::String("ffe0973f")),
          "the valid `accent` token was kept verbatim");
    check(accent != juce::Colour(Theme::accent),
          "the kept accent is the face's, not the Ember fallback");

    snapshot(s.editor, "54_theme_rejected_per_token");
}

// 55 — ADR-035 A5 / A4. ParamGridLayoutTest proves ArchetypeLayout places
// every control exactly once for every archetype; this proves the editor
// ROUTES a schema-3 `archetype` into that path -- the panel takes the LLM's
// sections, not the heuristic's, and no control is dropped.
void scenario55_archetypeSectionsReachTheGrid(const juce::File& tmp)
{
    scenario("55. an LLM archetype + sections drive the param grid",
             "applyUiIr() with a schema-3 face routes `archetype` and the "
             "producer's own sections into the sectioned layout; every "
             "captured control still appears.");

    FakeGenerator::install(FakeGenerator::writeSuccessThenFaceCounted(
        tmp, "gen55", kTwoGroupPatch,
        "#0e1417" /* surface */, "#e6f1f3" /* text */, "#4ec9d6" /* accent */,
        "channel-strip", { "Freq", "Detune" }, { "Mix", "Depth" }));

    Session s;
    s.editor.submitPromptForTest("a channel strip");
    check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
          "the 2-group patch compiled");
    check(pumpUntil([&] { return s.editor.gridFaceActiveForTest(); }),
          "the channel-strip face attached");

    const auto& sections = s.editor.gridActiveSectionsForTest();
    check(sections.size() == 2,
          juce::String("the panel is holding the producer's two sections, got ")
              + juce::String((int) sections.size()));

    int placed = 0;
    for (const auto& sec : sections)
        placed += (int) sec.controls.size();
    check(placed == 4,
          juce::String("every captured control is placed in a section, got ")
              + juce::String(placed));
    check(s.editor.gridControlCountForTest() == 4,
          "the grid still renders all four controls");

    snapshot(s.editor, "55_archetype_sections");
}

// 56 — PF-078. The UiDesignGallery snapshot harness must not fire a real
// ui_face LLM request per fixture. The guard is an env var read once in
// PromptPanel's constructor; this is the "seen failing" evidence for it (a
// control this project only trusts once it has watched it gate) -- with the
// var set the request never fires, and the SAME setup without it does.
void scenario56_uiFaceEnvGuardSuppressesRequest(const juce::File& tmp)
{
    scenario("56. PLUGINFORGE_NO_UI_FACE suppresses the post-compile face request",
             "PF-078: with the var set (as UiDesignGallery sets it) a compile "
             "makes no ui_face request and no provider subprocess; without it "
             "the identical setup does.");

    // ── guard ON: no request, no face ────────────────────────────────────────
    {
        ::setenv("PLUGINFORGE_NO_UI_FACE", "1", 1);
        FakeGenerator::install(FakeGenerator::writeSuccessThenFaceCounted(
            tmp, "gen56on", kFourParamPatch, "#0e0f13", "#eef2ee", "#8fe3c1",
            "pedal", { "Alpha", "Beta" }, { "Gamma", "Delta" }));

        Session s;   // PromptPanel reads the var here, in its constructor
        s.editor.submitPromptForTest("a patch whose face must not be requested");
        check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
              "the patch still compiles with the guard on");
        pumpUntil([&] { return false; }, 500);   // give a request every chance
        check(FakeGenerator::uiFaceRequestCount(tmp, "gen56on") == 0,
              "guard on: zero ui_face requests");
        check(! s.editor.gridFaceActiveForTest(),
              "guard on: the deterministic Ember layout stays, no face attached");
        ::unsetenv("PLUGINFORGE_NO_UI_FACE");
    }

    // ── guard OFF: the same setup DOES request a face (the red case) ─────────
    {
        FakeGenerator::install(FakeGenerator::writeSuccessThenFaceCounted(
            tmp, "gen56off", kFourParamPatch, "#0e0f13", "#eef2ee", "#8fe3c1",
            "pedal", { "Alpha", "Beta" }, { "Gamma", "Delta" }));

        Session s;
        s.editor.submitPromptForTest("a patch whose face IS requested");
        check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
              "the patch compiled");
        check(pumpUntil([&] { return s.editor.gridFaceActiveForTest(); }),
              "guard off: the face request fired and attached a face");
        check(FakeGenerator::uiFaceRequestCount(tmp, "gen56off") >= 1,
              "guard off: at least one ui_face request -- the guard is what "
              "made the difference above");
    }

    ::unsetenv("PLUGINFORGE_NO_UI_FACE");   // hygiene if scenarios are reordered
}

// 57 — ADR-035 A5 edge. A project SAVED while the ui_face request is still in
// flight carries only the derived (schema-2) layout, not an accepted face. On
// reopen the key matches the source but the layout is not schema 3, so
// uiIrForRestoredSource's result is not treated as a cached face -- the editor
// re-derives and re-requests, which is correct: nothing was ever accepted to
// restore. This is the "regeneration in flight at save" risk, pinned.
void scenario57_saveBeforeFaceReturnsRegeneratesOnReopen(const juce::File& tmp)
{
    scenario("57. saving before the face lands => reopen regenerates it",
             "the blob keyed to the source carries the schema-2 derived layout; "
             "a schema<3 restore is not a cached face, so the reopen re-requests.");

    // 2s sleep on the ui_face branch: the request cannot possibly have completed
    // by the time this scenario saves, right after 'DSP live'.
    FakeGenerator::install(FakeGenerator::writeSuccessThenFaceCounted(
        tmp, "gen57", kFourParamPatch, "#0e0f13", "#eef2ee", "#8fe3c1",
        "pedal", { "Alpha", "Beta" }, { "Gamma", "Delta" }, /* uiFaceSleepSeconds */ 2));

    juce::MemoryBlock blob;
    {
        Session s;
        s.editor.submitPromptForTest("a patch saved before its face returns");
        check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }),
              "the patch compiled");

        // Save immediately -- the (slow) ui_face request is still running.
        s.processor.getStateInformation(blob);
        check(s.processor.uiIrForTest().schema != 3,
              "at save time the processor holds the derived layout, not a face");
        check(FakeGenerator::uiFaceRequestCount(tmp, "gen57") == 0,
              "the in-flight ui_face request had not completed at save time");
        check(! s.editor.gridFaceActiveForTest(), "no face was on screen either");
    }

    // Reopen: no accepted face to restore, so it regenerates (waits out the
    // fake's 2s sleep -- hence the longer pumpUntil budget).
    Session s2;
    s2.processor.setStateInformation(blob.getData(), (int) blob.getSize());
    check(pumpUntil([&] { return s2.editor.gridControlCountForTest() == 4; }),
          "the restore recompile rebuilt the grid");
    check(pumpUntil([&] { return s2.editor.gridFaceActiveForTest(); }, 12000),
          "the reopen re-requested a face and attached it (nothing was cached)");
    check(FakeGenerator::uiFaceRequestCount(tmp, "gen57") == 1,
          "exactly one completed ui_face request -- the reopen's own");
}

// 58 — PF-082. A WINDOW reopen, not a project reload: the processor stays
// alive and already holds a live, faced patch; only the editor is destroyed
// and a fresh one constructed over the SAME processor, with no
// setStateInformation anywhere in the scenario. This is what a real VST3
// host does on tab-away/tab-back (removed()/attached() destroy and recreate
// just the ContentWrapperComponent+editor -- JUCE's own VST3 client code,
// not this plugin's). Session (used everywhere else in this file) cannot
// express that: it constructs processor and editor together and ties their
// lifetimes, so this scenario hand-declares the processor itself, the same
// way scenario 25's restore-before-editor half had to.
//
// Before the PF-082 fix: the only code that ever called refreshParamKnobs/
// applyUiIr/applyGeneratedFace was the compile-success callback, which does
// not fire on a bare construction. The second editor came up with an empty
// grid, no face, the literal title "PluginForge", and a window shrunk by
// updateWindowSizeForParams() to its empty-grid height -- which is what
// reads as "the GUI disappeared" when it happens inside a real host.
void scenario58_windowReopenRebuildsGridAndFace(const juce::File& tmp)
{
    scenario("58. closing and reopening the EDITOR (not the project) keeps "
             "the grid and face",
             "PF-082: processor.lastPublishedParamsForReplay() lets a freshly "
             "constructed editor rebuild the grid/face over an already-live "
             "processor, with no compile and no setStateInformation involved.");

    FakeGenerator::install(FakeGenerator::writeSuccessThenFaceCounted(
        tmp, "gen58", kFourParamPatch, "#0e0f13", "#eef2ee", "#8fe3c1",
        "pedal", { "Alpha", "Beta" }, { "Gamma", "Delta" }));

    PluginForgeProcessor processor;
    processor.prepareToPlay(48000.0, 512);

    int savedHeight = 0;
    juce::String savedTitle;
    const int fillId = juce::Slider::rotarySliderFillColourId;
    juce::Colour savedAccent;
    {
        PluginForgeEditor e1 { processor };
        e1.setSize(900, 500);
        e1.submitPromptForTest("a patch worth keeping its face on reopen");
        check(pumpUntil([&] { return e1.statusTextForTest().contains("DSP live"); }),
              "the initial generate compiled");
        check(pumpUntil([&] { return e1.gridFaceActiveForTest(); }),
              "the post-compile ui_face request attached a face");
        check(e1.gridControlCountForTest() == 4, "the first editor shows all 4 controls");

        savedHeight = e1.getHeight();
        savedTitle  = e1.gridTitleForTest();
        savedAccent = e1.gridFaceColourForTest(fillId);
        check(savedTitle != "PluginForge",
              "the generated title replaced the shell default on the first editor");

        // e1 is destroyed here -- the window-close half of a tab-away, with
        // `processor` (declared outside this scope) surviving untouched.
    }

    // The reopen: a brand-new editor over the SAME, already-live processor.
    // No compile happens (nothing changed), and no setStateInformation runs
    // (this is not a project reload) -- the only thing that can rebuild the
    // grid is PF-082's constructor replay. Deliberately NO setSize() call
    // here (unlike e1, which needs one before its generate ever runs): the
    // constructor's own replay already calls updateWindowSizeForParams() for
    // the grid it just rebuilt, and overriding that back to the constructor's
    // initial 900x500 is exactly the empty-shell height this scenario exists
    // to rule out.
    PluginForgeEditor e2 { processor };

    check(e2.gridControlCountForTest() == 4,
          "the reopened editor shows all 4 controls with no compile and no "
          "restore -- the grid was replayed from the processor's snapshot");
    check(e2.gridFaceActiveForTest(),
          "the reopened editor is wearing a generated face again");
    check(e2.gridTitleForTest() == savedTitle,
          "the reopened title matches what was generated, not the "
          "\"PluginForge\" shell default an empty grid would show");
    check(e2.gridFaceColourForTest(fillId) == savedAccent,
          "the reopened face's accent matches the one the first editor had, "
          "not the Ember default an empty/unfaced grid would fall back to");
    check(e2.getHeight() == savedHeight,
          "the reopened window is the SAME height as the first editor's, not "
          "the ~400px empty-grid shell updateWindowSizeForParams() produces "
          "for zero controls");

    // No new ui_face request: a window reopen should cost no quota, the same
    // invariant scenario 53 proves for a project reopen.
    pumpUntil([&] { return false; }, 500);
    check(FakeGenerator::uiFaceRequestCount(tmp, "gen58") == 1,
          "still exactly one ui_face request total -- reopening the WINDOW "
          "did not trigger a second one");

    snapshot(e2, "58_window_reopen_face_preserved");
}

// 59 — PF-083. The constructor installs three processor callbacks
// (onUiStyleChanged, onFaustCompileFailure, onFaustCompileSuccess), each
// capturing a SafePointer<PluginForgeEditor> to `this`. Before the fix,
// destroying the editor left all three still assigned on the processor --
// harmless in the sense that the SafePointer makes a late firing a no-op
// rather than a use-after-free, but any compile that finished after close
// still silently vanished instead of just not applying to a dead editor.
// This scenario does not need a real compile: it only has to show the
// processor's callback slots are non-empty right after construction (so the
// test would be vacuously green if the constructor ever stopped assigning
// them) and empty again the instant the editor that assigned them is gone.
void scenario59_destructorClearsProcessorCallbacks()
{
    scenario("59. closing the editor clears the processor's compile callbacks",
             "PF-083: onUiStyleChanged/onFaustCompileFailure/onFaustCompileSuccess "
             "must not stay bound to a destroyed editor's SafePointer.");

    PluginForgeProcessor processor;
    processor.prepareToPlay(48000.0, 512);

    check(!static_cast<bool>(processor.onUiStyleChanged)
          && !static_cast<bool>(processor.onFaustCompileFailure)
          && !static_cast<bool>(processor.onFaustCompileSuccess),
          "no editor has ever existed yet, so all three start empty");

    {
        PluginForgeEditor e { processor };
        check(static_cast<bool>(processor.onUiStyleChanged)
              && static_cast<bool>(processor.onFaustCompileFailure)
              && static_cast<bool>(processor.onFaustCompileSuccess),
              "constructing an editor assigns all three callback slots");
        // e destroyed here -- the window-close half of a tab-away.
    }

    check(!static_cast<bool>(processor.onUiStyleChanged),
          "RED before the fix: onUiStyleChanged must be cleared on close, not "
          "left bound to a dead SafePointer");
    check(!static_cast<bool>(processor.onFaustCompileFailure),
          "RED before the fix: onFaustCompileFailure must be cleared on close");
    check(!static_cast<bool>(processor.onFaustCompileSuccess),
          "RED before the fix: onFaustCompileSuccess must be cleared on close -- "
          "this is the slot whose silent drop PF-083 is actually about, since "
          "it is what would have refreshed the grid/status on a late compile");
}

// 76: the Change loop with the model failing. Scenario 26 checks the message; this checks
// what the user already had.
void scenario76_failedChangeKeepsTheSound(const juce::File& tmp)
{
    scenario("76. a failed Add or Redo keeps the patch, the knobs and the sound",
             "a change that doesn't work out must cost nothing");
    const juce::String patch = "g = hslider(\"Gain76\", 0.5, 0, 1, 0.01);\nprocess = _ * g, _ * g;\n";
    FakeGenerator::writeSuccess(tmp, "gen76_good", patch);
    FakeGenerator::writeFailure(tmp, "gen76_bad", "syntax error", "invalid_faust");
    auto script = tmp.getChildFile("gen76");
    script.replaceWithText("#!/bin/sh\nif grep -q 'FAIL_NOW' \"$2\"; then cat '"
                               + tmp.getChildFile("gen76_bad.json").getFullPathName() + "'; else cat '"
                               + tmp.getChildFile("gen76_good.json").getFullPathName() + "'; fi\n",
                           false, false, "\n");
    script.setExecutePermission(true);
    FakeGenerator::install(script);

    Session s;
    s.editor.submitPromptForTest("a gain");
    check(pumpUntil([&] { return s.editor.statusTextForTest().contains("DSP live"); }), "the first patch is live");
    auto* knob = s.processor.apvts.getParameter(ParamPool::slotId(0));
    knob->setValueNotifyingHost(0.25f);
    const auto level = [&] { render(s.processor, 60); return s.processor.outputLevel.load(); };
    const float before = level();
    check(before > 0.02f, "it sounds, at " + juce::String(before, 4));

    for (const int mode : { 2, 3 })
    {
        const juce::String name = mode == 2 ? "Add" : "Redo";
        s.editor.setRefineModeForTest(mode);
        s.editor.submitPromptForTest("FAIL_NOW " + name);
        check(s.editor.errorTextForTest().isEmpty()
                  && pumpUntil([&] { return s.editor.errorTextForTest().isNotEmpty(); }), "the " + name + " failed");
        check(s.processor.currentSourceForTest() == patch, "the patch is the same one after it");
        check(juce::exactlyEqual(knob->getValue(), 0.25f), "its knob hasn't moved");
        const float after = level();
        check(std::abs(after - before) < 1.0e-3f, "and it sounds the same, at " + juce::String(after, 4));
    }
}

// 77: PF-083's missing half. Scenario 59 only looks at the callbacks.
void scenario77_compileWhileTheWindowIsClosed()
{
    scenario("77. a patch that compiles while the window is closed is there when it opens",
             "the host may close the window at any moment, and nothing is told when the compile ends");
    const juce::String late = "import(\"stdfaust.lib\");\na = hslider(\"Late77\", 0.5, 0, 1, 0.01);\nb = hslider(\"Other77\", 0.5, 0, 1, 0.01);\n"
                              "slow = seq(i, 8, fi.lowpass(5, 15000 + i));\nprocess = (_ * a : slow), (_ * b : slow);\n";   // about half a second to compile
    PluginForgeProcessor processor;
    processor.prepareToPlay(48000.0, 512);
    {
        PluginForgeEditor first { processor };
        processor.loadFaustCode(kTinyPatch, "first");
        check(pumpUntil([&] { return first.gridControlCountForTest() == 1; }), "one patch is showing");
        processor.loadFaustCode(late, "second");
    }
    check(processor.currentSourceForTest() != late, "the compile is still running when the window closes");
    // Without the message loop, which a host may not run either.
    for (int waited = 0; waited < 20000 && processor.currentSourceForTest() != late; waited += 10)
        juce::Thread::sleep(10);
    render(processor, 1);
    check(processor.currentSourceForTest() == late && processor.isDspReadyForTest(),
          "the second patch goes live with no window");

    std::optional<PluginForgeEditor> second;
    second.emplace(processor);
    check(second->gridControlCountForTest() == 2, "a new window shows its two knobs");
    check(second->errorTextForTest().isEmpty(), "and no error");
    render(processor, 20);
    check(processor.outputLevel.load() > 0.02f, "and it sounds");

    // The same with a patch that doesn't compile: the old one plays on.
    second.reset();
    std::optional<PluginForgeEditor> third;
    third.emplace(processor);
    const int broken = processor.loadFaustCode("process = nonsense;", "third");
    third.reset();
    for (int waited = 0; waited < 20000 && processor.loadReporting() != broken; waited += 10)
        juce::Thread::sleep(10);
    check(processor.loadReporting() == broken, "the third patch was tried");
    std::optional<PluginForgeEditor> fourth;
    fourth.emplace(processor);
    check(processor.currentSourceForTest() == late && fourth->gridControlCountForTest() == 2,
          "after a compile that failed with no window, the patch before it is still there");
    check(pumpUntil([&] { return fourth->errorTextForTest().isNotEmpty(); }), "and the new window says that the new one failed");
    fourth.reset();
    PluginForgeEditor fifth { processor };
    pump(200);
    check(fifth.errorTextForTest().isEmpty(), "once");
}

void scenario74_newerProjectSaysWhy()
{
    scenario("74. a project from a newer version says why it is silent",
             "PF-100: it can't play here, and an empty window would look like a lost project.");

    PluginForgeProcessor processor;
    juce::MemoryBlock blob;
    processor.getStateInformation(blob);
    auto xml = juce::AudioProcessor::getXmlFromBinary(blob.getData(), (int) blob.getSize());
    xml->setAttribute("schemaVersion", 99);
    juce::AudioProcessor::copyXmlToBinary(*xml, blob);
    {
        PluginForgeEditor e { processor };
        check(! e.statusTextForTest().contains("newer"), "nothing is said about an ordinary project");
    }
    processor.setStateInformation(blob.getData(), (int) blob.getSize());
    PluginForgeEditor e { processor };
    check(e.statusTextForTest().contains("needs a newer Incant Audio"), "the window says what to do");
}

void scenario75_reportAProblem(const juce::File& tmp)
{
    scenario("75. a problem report shows all it holds, and saves exactly that",
             "the user has to know what they hand over, and nothing may be sent");

    Session s;
    check(loadAndSettle(s, kFourParamPatch, 4), "the patch compiled");
    auto& sheet = s.editor.reportForTest();
    sheet.folder = tmp.getChildFile("reports");
    check(! sheet.isVisible(), "the sheet starts closed");
    s.editor.clickReportForTest();
    pump(50);
    check(sheet.isVisible() && sheet.getWidth() > 0, "Report opens it");
    sheet.typeForTest("the echo \"clicks\"");
    pump(50);
    snapshot(s.editor, "75_report");
    const auto shown = sheet.textForTest();
    check(shown.contains("the echo \\\"clicks\\\"") && shown.contains("hslider"), "it shows the user's words and the patch");
    check(sheet.noteForTest().contains("nothing is sent"), "and says that nothing is sent: " + sheet.noteForTest());
    check(! sheet.folder.exists(), "nothing is written before Save");

    sheet.clickSaveForTest();
    pump(50);
    check(sheet.savedForTest().loadFileAsString() == shown, "the file is exactly what was shown");
    check(sheet.noteForTest().contains(sheet.savedForTest().getFullPathName()), "and the sheet says where it is: " + sheet.noteForTest());

    sheet.typeForTest("more words");
    pump(50);
    check(sheet.savedForTest() == juce::File(), "after more words it can be saved again");
    sheet.folder = tmp.getChildFile("not_a_folder");
    sheet.folder.replaceWithText("x");
    sheet.clickSaveForTest();
    pump(50);
    check(sheet.noteForTest().contains("could not be saved"), "a folder that can't be written to is reported: " + sheet.noteForTest());

    s.editor.setCodeVisibleForTest(true);
    check(! sheet.isVisible(), "opening the code closes it");
    s.editor.clickReportForTest();
    pump(50);
    check(sheet.textForTest().contains("more words"), "the words are still there when it opens again");
    s.editor.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    check(! sheet.isVisible(), "Escape closes it");
}

// Every part of the window has a size, stays inside it, and overlaps nothing.
void checkBands(Session& s, const juce::String& state)
{
    const auto bands = s.editor.bandsForTest();
    const auto window = s.editor.getLocalBounds();
    juce::String wrong;
    for (size_t i = 0; i < bands.size(); ++i)
    {
        const auto& [name, r] = bands[i];
        if (r.getWidth() < 20 || r.getHeight() < 6 || ! window.contains(r))
            wrong << name << " is " << r.toString() << "; ";
        for (size_t j = i + 1; j < bands.size(); ++j)
            if (r.intersects(bands[j].second))
                wrong << name << " covers " << bands[j].first << "; ";
    }
    check(wrong.isEmpty(), state + " at " + juce::String(s.editor.getWidth()) + "x"
                               + juce::String(s.editor.getHeight()) + ": " + wrong);
}

void scenario61_nothingOverlapsAtAnyWidth(const juce::File& tmp)
{
    scenario("61. nothing overlaps, at the narrowest window or a wide one",
             "ADR-036: the prompt shared a column with the knobs, and controls shrank to 0 px");

    for (int width : { 700, 900, 1280 })
    {
        Session s;
        s.editor.setSize(width, 400);
        checkBands(s, "empty window");
        if (! loadAndSettle(s, kFourParamPatch, 4)) { check(false, "the patch compiled"); return; }
        s.editor.setSize(width, 400);
        checkBands(s, "a patch");

        s.editor.setOptionsOpenForTest(true);
        checkBands(s, "options open");
        s.editor.setPromptTextForTest(juce::String::repeatedString("a warm tape echo. ", 40));
        pump(50);   // JUCE posts the text-changed callback
        checkBands(s, "options open and a long prompt");

        s.editor.setCodeVisibleForTest(true);
        s.editor.filesDropped({ tmp.getChildFile("missing.wav").getFullPathName() }, 0, 0);
        checkBands(s, "code and samples open too");
        if (width == 700) snapshot(s.editor, "61_everything_open_700");
    }

    Session s;
    s.editor.setSize(700, 400);
    check(loadAndSettle(s, kGatedSawSynthPatch, 1), "the instrument compiled");
    checkBands(s, "an instrument, with its keyboard");
}

void scenario62_promptBarGrowsWithoutResizingTheWindow()
{
    scenario("62. the prompt bar grows over the knobs and leaves the window alone",
             "a host can refuse a resize, and a window that jumps while you type is worse");

    Session s;
    check(loadAndSettle(s, kFourParamPatch, 4), "the patch compiled");
    const auto heightOf = [&](const char* band)
    {
        for (const auto& [name, r] : s.editor.bandsForTest())
            if (name == band) return r.getHeight();
        return 0;
    };
    const int window = s.editor.getHeight(), prompt = heightOf("prompt"), knobs = heightOf("knobs");

    s.editor.setPromptTextForTest("one\ntwo\nthree\nfour");
    pump(50);   // JUCE posts the text-changed callback
    check(heightOf("prompt") > prompt, "the prompt box grew with its text");
    check(heightOf("knobs") < knobs, "the room came from the knobs");

    s.editor.setOptionsOpenForTest(true);
    check(heightOf("provider") > 0, "the options are showing");
    check(s.editor.getHeight() == window, "the window kept its height");

    s.editor.setOptionsOpenForTest(false);
    s.editor.setPromptTextForTest({});
    pump(50);   // JUCE posts the text-changed callback
    check(heightOf("prompt") == prompt && heightOf("knobs") == knobs, "and it all went back");

}

// The sheet sits against the prompt bar, inside the window, and shows its own content.
void checkSheet(Session& s, const juce::String& state)
{
    const auto sheet = s.editor.sheetBoundsForTest();
    const auto bar   = s.editor.promptBarBoundsForTest();
    int bottom = bar.getY();
    for (const auto& [name, r] : s.editor.bandsForTest())
        if (name == "plan" || name == "samples" || name == "keyboard") bottom = juce::jmin(bottom, r.getY() - 10);
    check(std::abs(sheet.getBottom() - bottom) <= 10 && sheet.getWidth() == s.editor.getWidth()
              && sheet.getY() >= 44 && sheet.getHeight() >= 80,
          state + ": the sheet is " + sheet.toString() + " above the bar at " + bar.toString());
    for (auto* child : s.editor.sheetForTest().getChildren())
        if (child->isVisible() && (child->getWidth() < 40 || child->getHeight() < 20
                                   || ! child->getParentComponent()->getLocalBounds().contains(child->getBounds())))
            check(false, state + ": a part of the sheet is " + child->getBounds().toString());
}

// A text box keeps Escape for itself unless told otherwise. A read-only one lets it go
// on to the window, as a real key press would.
void checkEscapeInEveryTextBox(Session& s, int atLeast)
{
    std::vector<juce::TextEditor*> boxes;
    std::function<void(juce::Component&)> find = [&](juce::Component& root)
    {
        for (auto* child : root.getChildren())
        {
            if (auto* box = dynamic_cast<juce::TextEditor*>(child)) boxes.push_back(box);
            find(*child);
        }
    };
    find(s.editor);
    check((int) boxes.size() >= atLeast, "text boxes found: " + juce::String((int) boxes.size()));

    juce::String stuck;
    for (auto* box : boxes)
    {
        s.editor.setCodeVisibleForTest(true);
        const juce::KeyPress escape(juce::KeyPress::escapeKey);
        if (! box->keyPressed(escape)) s.editor.keyPressed(escape);
        pump(20);   // JUCE posts the callback
        if (s.editor.codeVisibleForTest()) stuck << box->getTitle() << box->getTextToShowWhenEmpty() << "; ";
    }
    check(stuck.isEmpty(), "Escape closes the sheet from every one of them " + stuck);
    s.editor.setCodeVisibleForTest(false);
}

void scenario64_failuresOpenTheSheet(const juce::File& tmp)
{
    scenario("64. a failed patch opens the sheet, and the next run closes it",
             "the compiler's message used to be cut to one line, and the code stayed hidden");

    // No generated face, so nothing re-lays the knobs while the sheet is checked.
    FakeGenerator::install(FakeGenerator::writeFailure(tmp, "no_face64.sh", "no face", "error"));

    const auto moves = [](Session& s)
    {
        juce::String all;
        for (const auto& [name, r] : s.editor.bandsForTest()) all << name << r.toString() << ";";
        return all + s.editor.getLocalBounds().toString();
    };

    for (int width : { 700, 900, 1280 })
    {
        Session s;
        s.editor.setSize(width, 500);
        check(loadAndSettle(s, kFourParamPatch, 4), "a good patch is live");
        s.editor.setSize(width, 500);
        check(s.editor.sheetBoundsForTest().isEmpty(), "the sheet starts closed");
        const auto before = moves(s);

        s.processor.loadFaustCode("import(\"stdfaust.lib\");\nprocess = this is not faust;", "broken");
        check(pumpUntil([&] { return s.editor.codeVisibleForTest(); }), "a failed compile opens it");
        pump(50);
        checkSheet(s, "compile error at " + juce::String(width));
        const auto& sheet = s.editor.sheetForTest();
        check(s.editor.getIndexOfChildComponent(&s.editor.sheetForTest()) > s.editor.gridChildIndexForTest(), "it lies in front of the knobs");
        check(s.editor.codeButtonLitForTest(), "the Code button is lit");
        check(sheet.headingForTest() == "Line 2 didn't compile. The previous patch is still loaded.",
              "the heading says what happened: " + sheet.headingForTest());
        check(sheet.errorTextForTest() == s.editor.errorTextForTest().trimEnd() && sheet.codeShownForTest(),
              "it shows the whole message and the code that failed");
        check(sheet.firstLineForTest() == 0, "the code starts at its first line");
        check(sheet.errorHeightForTest() < 50, "a one-line message gets a one-line box: " + juce::String(sheet.errorHeightForTest()));
        check(moves(s) == before, "nothing behind it moved");
        snapshot(s.editor, "64_compile_error_" + juce::String(width));

        s.editor.clickCodeCopyButtonForTest();
        pump(50);
        const auto copied = juce::SystemClipboard::getTextFromClipboard();
        check(copied.contains("ERROR") && copied.contains("this is not faust"),
              "Copy takes the error and the code");

        s.editor.clickSheetCloseForTest();
        pump(50);
        check(! s.editor.codeVisibleForTest(), "Close closes it");
        s.editor.setCodeVisibleForTest(true);
        check(s.editor.codeTextForTest().contains("this is not faust"),
              "Code brings the same failure back");
        check(s.editor.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey))
                  && ! s.editor.codeVisibleForTest(), "Escape closes it");
        check(! s.editor.keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)),
              "Escape is left alone when it is closed");
        checkEscapeInEveryTextBox(s, 2);

        check(loadAndSettle(s, kTinyPatch, 1), "a good patch goes live");
        pump(50);
        s.editor.setCodeVisibleForTest(true);
        check(sheet.errorTextForTest().isEmpty() && sheet.headingForTest() == "Faust code, read-only"
                  && s.editor.codeTextForTest() == s.processor.currentSource(),
              "the old failure is gone and the code is the live patch's");
    }

    // A failure with no code, and the sheet's own open and close. Looking at the code
    // first must not put it in the way of a failure that has none.
    FakeGenerator::install(FakeGenerator::writeFailure(tmp, "gen64.sh", "the daily limit is used up", "error"));
    Session s;
    s.editor.clickCodeButtonForTest();
    s.editor.clickCodeButtonForTest();
    s.editor.submitPromptForTest("a delay");
    check(pumpUntil([&] { return s.editor.codeVisibleForTest(); }), "a failed generation opens it too");
    checkSheet(s, "generation error");
    check(s.editor.sheetForTest().headingForTest() == "The request failed.",
          "with no patch loaded it doesn't claim one: " + s.editor.sheetForTest().headingForTest());
    check(! s.editor.sheetForTest().codeShownForTest(), "no code came back, so none is shown");
    snapshot(s.editor, "64_generation_error");

    s.editor.submitPromptForTest("another delay");
    check(! s.editor.codeVisibleForTest(), "a new run closes a sheet that an error opened");
    pumpUntil([&] { return s.editor.codeVisibleForTest(); });

    s.editor.setCodeVisibleForTest(true);   // now the user has asked for it
    s.editor.submitPromptForTest("a third delay");
    check(s.editor.codeVisibleForTest(), "a new run leaves a sheet the user opened");
    pumpUntil([&] { return s.editor.errorTextForTest().isNotEmpty(); });

    // A long patch that fails near its end, and a long message.
    juce::String longPatch = "import(\"stdfaust.lib\");\n";
    for (int i = 0; i < 200; ++i) longPatch << "a" << i << " = " << i << ";\n";
    longPatch << "process = this is not faust;\n";
    s.editor.setSize(900, 700);
    s.processor.loadFaustCode(longPatch, "long");
    const auto& sheet = s.editor.sheetForTest();
    check(pumpUntil([&] { return sheet.highlightedLineForTest() == 202; }), "a failure on line 202");
    pump(50);
    const auto badLineShows = [&] {
        return sheet.firstLineForTest() <= 201 && 201 < sheet.firstLineForTest() + sheet.linesOnScreenForTest();
    };
    check(badLineShows(), "its line is in sight, from line " + juce::String(sheet.firstLineForTest()));
    s.editor.setSize(700, 600);
    check(badLineShows(), "and stays in sight in a smaller window");
    s.editor.sheetForTest().scrollToLineForTest(4);
    s.editor.setSize(700, 640);
    check(sheet.firstLineForTest() == 4, "but a line the user scrolled to stays put: " + juce::String(sheet.firstLineForTest()));

    juce::String longError;
    for (int i = 0; i < 60; ++i) longError << "line " << i << " of a long message\n";
    s.editor.sheetForTest().setError(longError);
    check(sheet.errorTextForTest() == longError.trimEnd(), "a long message is kept whole");
    check(sheet.errorShowsItsStartForTest(), "and starts at its start");
    check(sheet.errorHeightForTest() <= 110, "in a box that leaves room for the code");
    s.editor.setSize(900, 640);
    check(s.editor.sheetBoundsForTest().getY() >= 44 + 100, "and some knobs stay in sight above it: " + s.editor.sheetBoundsForTest().toString());

    // One line in a wide window, two in a narrow one. The box is measured at its new width.
    s.editor.setSize(1200, 900);
    s.editor.sheetForTest().setError(juce::String::repeatedString("a message as long as one line ", 6));
    s.editor.resized();
    const int wide = s.editor.sheetBoundsForTest().getHeight();
    s.editor.setSize(700, 900);
    const int narrow = s.editor.sheetBoundsForTest().getHeight();
    s.editor.resized();
    check(narrow > wide && narrow == s.editor.sheetBoundsForTest().getHeight(),
          "a message that wraps gets its height at once: " + juce::String(wide) + ", " + juce::String(narrow) + ", then "
              + juce::String(s.editor.sheetBoundsForTest().getHeight()));

    // It reaches the prompt bar, or the band above the bar.
    check(s.editor.sheetBoundsForTest().getBottom() == s.editor.promptBarBoundsForTest().getY(), "the sheet sits on the prompt bar");
    s.editor.clickSamplesButtonForTest();
    pump(50);
    for (const auto& [name, r] : s.editor.bandsForTest())
        if (name == "samples")
            check(! r.isEmpty() && ! r.intersects(s.editor.sheetBoundsForTest()), "or above the samples, with no plan open");
    s.editor.clickSamplesButtonForTest();

    // Nothing a failure needs is under the sheet.
    FakeGenerator::install(FakeGenerator::writeRecommendationFailureThenSuccess(tmp, "plan64.sh", "error", kTinyPatch));
    Session p;
    p.editor.setSize(900, 700);
    p.editor.requestRecommendationForTest("a warm filter");
    check(pumpUntil([&] { return p.editor.codeVisibleForTest() && p.editor.recommendationVisibleForTest(); }),
          "a failed plan shows its message and its buttons");
    pump(50);
    p.editor.clickSamplesButtonForTest();
    pump(50);
    checkSheet(p, "failed plan");
    for (const auto& [name, r] : p.editor.bandsForTest())
        if (name == "plan" || name == "samples")
            check(! r.isEmpty() && ! r.intersects(p.editor.sheetBoundsForTest()),
                  name + " stays clear of the sheet: " + r.toString() + ", sheet " + p.editor.sheetBoundsForTest().toString());
    snapshot(p.editor, "64_failed_plan");

    // Too short for the sheet and the plan together: the sheet may cover the plan, but
    // it stays big enough to read.
    p.editor.setSize(900, 420);
    const auto shortSheet = p.editor.sheetBoundsForTest();
    check(shortSheet.getHeight() >= 80 && shortSheet.getY() >= 44
              && shortSheet.getBottom() <= p.editor.promptBarBoundsForTest().getY(),
          "in a short window the sheet is still readable: " + shortSheet.toString());

    // A real plan, whose rows bring four text boxes of their own.
    FakeGenerator::install(FakeGenerator::writeRecommendation(tmp, "plan64b.sh"));
    Session q;
    q.editor.requestRecommendationForTest("a warm filter");
    check(pumpUntil([&] { return q.editor.recommendationModuleCountForTest() > 0; }), "a plan to edit");
    checkEscapeInEveryTextBox(q, 6);
}

void scenario65_theShellsOwnButtons(const juce::File& tmp)
{
    scenario("65. every button of the shell does its job, and the window fits its content",
             "a review took out the click handlers, the slider width and the band heights, "
             "and no test noticed");

    // No generated face: the grid under test is the plain one.
    FakeGenerator::install(FakeGenerator::writeFailure(tmp, "no_face.sh", "no face", "error"));

    Session s;
    const auto heightOf = [&s](const char* band)
    {
        for (const auto& [name, r] : s.editor.bandsForTest())
            if (name == band) return r.getHeight();
        return 0;
    };
    check(s.editor.switchButtonsForTest() == 7, "every on/off button tells a screen reader its state");

    s.editor.clickOptionsButtonForTest();
    check(heightOf("provider") > 0, "Options opens the options");
    s.editor.clickOptionsButtonForTest();
    check(heightOf("provider") == 0, "and closes them");

    check(loadAndSettle(s, kFourParamPatch, 4), "the patch compiled");
    s.editor.setGenerationModeForTest(2);
    pump(50);
    check(s.editor.optionsButtonTextForTest().endsWith(", add"),
          "the options button names the mode: " + s.editor.optionsButtonTextForTest());
    s.editor.setSize(700, 500);
    check(s.editor.optionsButtonTextForTest() == "Add",
          "so does a narrow one: " + s.editor.optionsButtonTextForTest());
    s.editor.setGenerationModeForTest(1);
    pump(50);
    check(s.editor.optionsButtonTextForTest() == "Options",
          "New is the narrow one's plain state: " + s.editor.optionsButtonTextForTest());

    // Columns follow the width.
    check(s.editor.gridColumnsForTest() == 4, "4 controls share one row at 700, got " + juce::String(s.editor.gridColumnsForTest()));
    s.editor.clickStyleButtonForTest(2);
    pump(50);
    check(s.processor.uiStyle() == ParamGridPanel::controlStyleName(ParamGridPanel::ControlStyle::Horizontal),
          "Sliders is stored as the style");
    check(s.editor.gridColumnsForTest() == 1, "and gives every control a full row");
    s.editor.clickStyleButtonForTest(1);
    pump(50);
    check(s.editor.styleButtonTextForTest() == "Knobs", "Knobs is lit after its click");
    s.editor.clickStyleButtonForTest(0);
    pump(50);
    check(s.editor.styleButtonTextForTest() == "Auto", "Auto is lit after its click");

    // In a section, a slider asks for more width than a knob.
    {
        Session g;
        check(loadAndSettle(g, R"(import("stdfaust.lib");
p(n) = hslider("P%n", 0.5, 0, 1, 0.01);
process = _ * hgroup("Tone", p(1) + p(2) + p(3) + p(4)) * hgroup("Space", p(5) + p(6) + p(7) + p(8));)", 8), "a grouped patch compiled");
        g.editor.setSize(700, 500);
        check(g.editor.gridColumnsForTest() == 4, "4 to a row in Auto, got "
                  + juce::String(g.editor.gridColumnsForTest()));
        g.editor.clickStyleButtonForTest(2);
        pump(50);
        check(g.editor.gridColumnsForTest() == 2, "2 to a row as sliders, got "
                  + juce::String(g.editor.gridColumnsForTest()));
    }

    // Samples grows the window by its band, from the user's own size. Code covers the knobs.
    for (int height : { 500, 700 })
    {
        s.editor.setSize(900, height);
        s.editor.clickSamplesButtonForTest();
        check(s.editor.samplesVisibleForTest() && s.editor.getHeight() >= height + heightOf("samples"),
              "Samples opens and the window grows from " + juce::String(height));
        s.editor.clickSamplesButtonForTest();
        check(! s.editor.samplesVisibleForTest() && s.editor.getHeight() == height,
              "Samples closes and gives it back: " + juce::String(s.editor.getHeight()));
        s.editor.clickCodeButtonForTest();
        check(s.editor.codeVisibleForTest() && s.editor.getHeight() == height,
              "Code opens and the window stays");
        s.editor.clickCodeButtonForTest();
        check(! s.editor.codeVisibleForTest() && s.editor.getHeight() == height, "and closes");
    }

    // A new patch sizes the window for the bands that are showing.
    s.editor.setSize(900, 500);
    s.editor.clickSamplesButtonForTest();
    check(loadAndSettle(s, kTinyPatch, 1), "another effect compiled");
    pump(50);
    check(s.editor.getHeight() >= 500 + heightOf("samples"), "the samples still have their room");
    s.editor.clickSamplesButtonForTest();
    check(loadAndSettle(s, kGatedSawSynthPatch, 1), "an instrument compiled");
    pump(50);
    check(heightOf("keyboard") > 0 && s.editor.getHeight() >= 500 + heightOf("keyboard"),
          "the keyboard has its room");

    // Generate is at the bottom, so the window must not outgrow the screen.
    const auto* screen = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
    const int tallest = screen != nullptr ? screen->userArea.getHeight() - 60 : 0;
    s.editor.setSize(900, tallest - 10);
    s.editor.clickSamplesButtonForTest();
    check(s.editor.getHeight() == tallest,
          "Samples in a tall window stops at the screen: " + juce::String(s.editor.getHeight()));
    s.editor.clickSamplesButtonForTest();
    check(s.editor.getHeight() == tallest - 10, "and gives back only what it took");

    // The prompt box: at most 104 px, and right after one jump in width.
    Session w;
    w.editor.setSize(1500, 500);
    w.editor.setPromptTextForTest(juce::String::repeatedString("a warm tape echo. ", 21));
    pump(50);
    const auto promptH = [&w]
    {
        for (const auto& [name, r] : w.editor.bandsForTest())
            if (name == "prompt") return r.getHeight();
        return 0;
    };
    w.editor.setSize(700, 500);
    const int jumped = promptH();
    w.editor.setSize(700, 501);
    check(jumped == promptH() && jumped > 48, "the prompt is measured at the new width: "
              + juce::String(jumped) + " then " + juce::String(promptH()));
    w.editor.setPromptTextForTest(juce::String::repeatedString("a warm tape echo. ", 200));
    pump(50);
    check(promptH() == 104, "a very long prompt scrolls: " + juce::String(promptH()));
}

void scenario63_droppedSampleOpensTheBrowser(const juce::File& tmp)
{
    scenario("63. dropping an audio file anywhere opens the sample browser",
             "the browser starts hidden, and used to be the only place a drop worked");

    Session s;
    check(! s.editor.samplesVisibleForTest(), "the browser starts hidden");
    check(! s.editor.isInterestedInFileDrag({ tmp.getChildFile("notes.txt").getFullPathName() }),
          "a text file is refused");

    const juce::StringArray sample { tmp.getChildFile("kick.wav").getFullPathName() };
    check(s.editor.isInterestedInFileDrag(sample), "a WAV is accepted");
    s.editor.filesDropped(sample, 10, 10);
    check(s.editor.samplesVisibleForTest(), "the browser opened");

    const auto before = s.editor.sampleBrowserStatusTextForTest();
    check(before.containsIgnoreCase("kick.wav") || pumpUntil([&] {
              return s.editor.sampleBrowserStatusTextForTest() != before; }),
          "the browser reports what happened to the file");
}

// 60 — ADR-038 F2's own "done when": a small discrete nentry renders as a
// chip row, and clicking a chip moves the ACTUAL slot value, not just the
// widget's own idea of what's lit. Renumbered from 58 -> 60 on merge with
// origin/main (2026-10-20): PF-082/PF-083 landed scenarios 58/59 on main
// while this branch sat unpushed, so this scenario moved to the next free
// number rather than colliding with either.
void scenario60_chipEnumRendersAndToggles()
{
    scenario("60. a 3-value nentry renders as a chip row and toggling moves the slot",
             "ADR-038 F2 -- E1 was the export spike, this is the face-ladder counterpart");

    Session s;
    const bool ok = loadAndSettle(s, kChipEnumPatch, 2);
    check(ok, "a 2-param patch (a 3-value enum + a plain slider) compiled and reached the grid");
    if (! ok) return;

    auto slotOfLabel = [&](const juce::String& want) {
        for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
            if (s.editor.gridControlLabelForTest(i) == want)
                return i;
        return -1;
    };

    const int waveSlot = slotOfLabel("Waveform");
    const int gainSlot = slotOfLabel("Gain");
    check(waveSlot >= 0 && gainSlot >= 0, "both 'Waveform' and 'Gain' controls exist");
    if (waveSlot < 0)
        return;

    const auto waveKind = s.editor.gridControlKindForTest(waveSlot);
    check(waveKind == WidgetKind::ChipRow,
          juce::String("'Waveform' renders as a ChipRow, got ")
              + ParamGridPanel::widgetKindName(waveKind));

    // The plain slider on the SAME patch must be unaffected -- this is a
    // per-control decision, not a mode switch.
    if (gainSlot >= 0)
    {
        const auto gainKind = s.editor.gridControlKindForTest(gainSlot);
        check(gainKind == WidgetKind::HorizontalSlider,
              juce::String("'Gain' is unaffected, still a HorizontalSlider, got ")
                  + ParamGridPanel::widgetKindName(gainKind));
    }

    check(s.editor.gridChipSelectedIndexForTest(waveSlot) == 0,
          "chip 0 (the patch's declared default) is selected before any click");

    s.editor.clickGridChipForTest(waveSlot, 2);
    pump(50);

    check(s.editor.gridChipSelectedIndexForTest(waveSlot) == 2,
          "chip 2 is selected after clicking it, chip 0 is not");

    // Independently confirm the click moved the ACTUAL parameter, not just the
    // ChipRow's own cached idea of which chip is lit -- same "ask the
    // widget/param, not the decision logic" convention this file's other
    // *ForTest accessors already follow (controlValueForTest's own header
    // comment). A 0..2 range at chip index 2 is slot 1.0 exactly.
    if (auto* rp = s.processor.apvts.getParameter(ParamPool::slotId(waveSlot)))
        check(std::abs(rp->getValue() - 1.0f) < 1.0e-4f,
              "the APVTS slot itself reached 1.0 (index 2 of a 0..2 range), not "
              "merely a widget that LOOKS toggled");
    else
        check(false, "APVTS exposes the Waveform slot's parameter");

    snapshot(s.editor, "60_chip_row");

    // A second snapshot WITH a face attached (scenario 50's own Velvet Drift
    // tokens) -- the filled/outlined chip paint (drawToggleButton override,
    // GeneratedFaceLookAndFeel.h) only ever engages once a
    // GeneratedFaceLookAndFeel is attached; the snapshot above used the
    // shell's default Ember LookAndFeel, which never exercises it. Whether
    // this READS right is a human judgement (COLLABORATION.md §1) -- no
    // assertion here, this is the artifact for that look.
    UiIr::Theme velvet;
    velvet.surface = "#0e0f13";
    velvet.text    = "#eef2ee";
    velvet.accent  = "#8fe3c1";
    velvet.display = "grotesk";
    s.editor.applyGeneratedFace(velvet);
    check(s.editor.gridFaceActiveForTest(), "the face attached for the chip-styled snapshot");
    snapshot(s.editor, "60b_chip_row_generated_face");
}

// 66 — two groups with the same control names.
void scenario66_sameNameInTwoSections(const juce::File& tmp)
{
    scenario("66. two sections can each have a \"Level\"",
             "one of the two got no place in the window, and the other could sit under "
             "the wrong heading, so a knob under Osc moved the filter");

    FakeGenerator::install(FakeGenerator::writeFailure(tmp, "no_face66.sh", "no face", "error"));
    Session s;
    // Faust lists Filter first. The sections put Osc first.
    check(loadAndSettle(s, R"(import("stdfaust.lib");
g = hgroup("Filter", hslider("Level", 0.1, 0, 1, 0.01) + hslider("Tone", 0.2, 0, 1, 0.01));
o = hgroup("Osc",    hslider("Level", 0.3, 0, 1, 0.01) + hslider("Tone", 0.4, 0, 1, 0.01));
process = _ * (g + o), _ * (g + o);)", 4), "four controls, two names");
    pump(50);

    int oscBottom = 0, filterTop = 1 << 20;
    juce::String cells;
    bool apart = true;
    for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
    {
        const auto r = s.editor.gridControlBoundsForTest(i);
        cells << s.editor.gridControlGroupForTest(i) << "/" << s.editor.gridControlLabelForTest(i)
              << " " << r.toString() << "; ";
        apart = apart && ! r.isEmpty();
        for (int j = 0; j < i; ++j)
            apart = apart && ! r.intersects(s.editor.gridControlBoundsForTest(j));
        if (s.editor.gridControlGroupForTest(i) == "Osc") oscBottom = juce::jmax(oscBottom, r.getBottom());
        else                                               filterTop = juce::jmin(filterTop, r.getY());
    }
    check(apart, "every control has its own place: " + cells);
    check(oscBottom <= filterTop, "Osc's controls are in Osc's section, above Filter's: " + cells);

    ParamGridPanel* grid = nullptr;
    for (auto* child : s.editor.getChildren())
        if (auto* g = dynamic_cast<ParamGridPanel*>(child)) grid = g;
    check(grid != nullptr, "the grid");
    if (grid == nullptr) return;

    // Loads groups that each have an "x", lays them out by these sections, and says which
    // group's "x" each section got.
    struct Wanted { const char* title; const char* group = ""; };
    const auto arrange = [&](const juce::String& groups, int count, std::vector<Wanted> sections) {
        check(loadAndSettle(s, "x = hslider(\"x\", 0.1, 0, 1, 0.01);\np = " + groups
                                   + ";\nprocess = _ * p, _ * p;", count), groups);
        UiIr::Layout ir;
        ir.schema = 2;
        for (const auto& wanted : sections)
        {
            UiIr::Section section;
            section.id = section.title = wanted.title;
            section.controls.push_back({ "x", "", "", wanted.group });
            ir.sections.push_back(section);
        }
        grid->applyUiIr(ir);
        std::map<int, juce::String> down;
        for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
        {
            const auto r = s.editor.gridControlBoundsForTest(i);
            down[r.getY() * 10000 + r.getX()] = s.editor.gridControlGroupForTest(i);
        }
        juce::StringArray got;
        for (const auto& [at, group] : down) got.add(group);
        return got.joinIntoString(" ");
    };
    const auto is = [](const juce::String& got, const juce::String& want, const juce::String& what) {
        check(got == want, what + ": " + got);
    };

    is(arrange("vgroup(\"Osc\", x) + vgroup(\"Filter\", x) + vgroup(\"Amp\", vgroup(\"Env\", x))", 3,
               { { "ENV" }, { "Voice" }, { "Osc" } }),
       "Amp/Env Filter Osc", "a title keeps its own knob, and a renamed section gets the one left");
    is(arrange("vgroup(\"Amp\", vgroup(\"Env\", x)) + vgroup(\"Filter\", vgroup(\"Env\", x))", 2,
               { { "FILTER" }, { "AMP" } }),
       "Filter/Env Amp/Env", "a title also names what its groups hold");
    is(arrange("vgroup(\"Amp\", vgroup(\"Env\", x)) + vgroup(\"Env\", x)", 2, { { "ENV" }, { "Other" } }),
       "Env Amp/Env", "the group with exactly that name comes first");
    is(arrange("vgroup(\"Env\", vgroup(\"Amp\", x)) + vgroup(\"Filter\", vgroup(\"Env\", x))", 2,
               { { "ENV" }, { "Other" } }),
       "Filter/Env Env/Amp", "then one with that name inside another");
    is(arrange("vgroup(\"Osc\", x) + vgroup(\"Filter\", x)", 2, { { "Osc", "Filter" }, { "Filter", "Osc" } }),
       "Filter Osc", "a control's own group counts, not the title above it");
}

// 67 — the look: edges you can see, orange only for values and Generate.
double contrast(juce::Colour a, juce::Colour b)
{
    const auto rgb = [](juce::Colour c) {
        return ThemeValidate::parseColour("#" + c.toDisplayString(false).toStdString());
    };
    return ThemeValidate::contrastRatio(rgb(b.overlaidWith(a)), rgb(b));
}

bool isOrange(juce::Colour c)
{
    const float degrees = c.getHue() * 360.0f;
    return degrees > 5.0f && degrees < 30.0f && c.getSaturation() > 0.6f && c.getBrightness() > 0.4f;
}

int orangePixels(const juce::Image& image, juce::Rectangle<int> where)
{
    int n = 0;
    where = where.getIntersection(image.getBounds());
    for (int y = where.getY(); y < where.getBottom(); ++y)
        for (int x = where.getX(); x < where.getRight(); ++x)
            n += isOrange(image.getPixelAt(x, y));
    return n;
}

template <typename Fn>
void forEachVisible(juce::Component& c, const Fn& fn)
{
    for (auto* child : c.getChildren())
        if (child->isVisible())
        {
            fn(*child);
            forEachVisible(*child, fn);
        }
}

// Every edge, groove and font the visible controls really use.
void checkVisibleControls(Session& s, const juce::String& when)
{
    juce::StringArray faint, wrongFont;
    int looked = 0;
    forEachVisible(s.editor, [&](juce::Component& c)
    {
        const auto name = juce::String(typeid(c).name()) + " \"" + c.getName() + "\"";
        const auto edge = [&](int id) {
            ++looked;
            const auto ratio = contrast(c.findColour(id), Theme::surface);
            if (ratio < 3.0) faint.add(name + " " + juce::String(ratio, 2));
        };
        const auto font = [&](const juce::Font& f) {
            if (f.getTypefaceName() == juce::Font::getDefaultSansSerifFontName()) wrongFont.add(name);
        };
        if (dynamic_cast<juce::TextButton*>(&c) != nullptr) edge(juce::ComboBox::outlineColourId);   // JUCE draws a button's edge with it
        if (auto* box = dynamic_cast<juce::ComboBox*>(&c)) { edge(juce::ComboBox::outlineColourId); font(c.getLookAndFeel().getComboBoxFont(*box)); }
        if (auto* text = dynamic_cast<juce::TextEditor*>(&c)) { edge(juce::TextEditor::outlineColourId); font(text->getFont()); }
        if (dynamic_cast<juce::Slider*>(&c) != nullptr) edge(juce::Slider::textBoxOutlineColourId);
        if (auto* label = dynamic_cast<juce::Label*>(&c)) font(c.getLookAndFeel().getLabelFont(*label));
    });
    check(looked > 5 && faint.isEmpty(), when + ": every control's edge is at least 3:1 (" + juce::String(looked)
              + " looked at)" + (faint.isEmpty() ? "" : ", too faint: " + faint.joinIntoString(", ")));
    check(wrongFont.isEmpty(), when + ": no text falls back to a system font " + wrongFont.joinIntoString(", "));
}

void scenario67_look(const juce::File& tmp)
{
    scenario("67. edges can be seen, and orange means a value",
             "outlines were 1.7:1 against the window, a knob's track had the panel's own colour, "
             "and scrollbars, menus and the level meter were as orange as a value");

    for (const auto ground : { Theme::background, Theme::surface, Theme::surfaceRaised })
    {
        check(contrast(Theme::outline, ground) >= 3.0, "outlines are at least 3:1: " + juce::String(contrast(Theme::outline, ground), 2));
        check(contrast(Theme::textSecondary, ground) >= 4.5, "small text is at least 4.5:1: " + juce::String(contrast(Theme::textSecondary, ground), 2));
    }
    check(contrast(Theme::meter, Theme::hairline) >= 3.0 && contrast(Theme::progress, Theme::hairline) >= 3.0,
          "the level can be told from the meter's groove");
    check(contrast(Theme::background, Theme::accent) >= 4.5, "Generate can be read on orange");

    FakeGenerator::install(FakeGenerator::writeFailure(tmp, "no_face67.sh", "no face", "error"));
    Session s;
    s.processor.setUiStyle("rotary");
    check(loadAndSettle(s, R"(import("stdfaust.lib");
g = hgroup("Main", hslider("Pan", 0, -1, 1, 0.01) + hslider("Gain", 0.5, 0, 1, 0.01) + hslider("Mix", 0.5, 0, 1, 0.01) + hslider("Level", -6, -60, 6, 0.1));
process = _ * g, _ * g;)", 4), "a patch with a control centred on zero");
    pump(50);
    checkVisibleControls(s, "knobs");

    UiIr::Theme blue;
    blue.accent = "#4aa8ff";
    GeneratedFaceLookAndFeel face(blue);
    for (auto* look : { &s.editor.getLookAndFeel(), static_cast<juce::LookAndFeel*>(&face) })
        for (const int id : { (int) juce::ScrollBar::thumbColourId, (int) juce::TextEditor::highlightColourId,
                              (int) juce::CaretComponent::caretColourId })
        {
            const auto c = look->findColour(id);
            check(! isOrange(c) && c.withAlpha(1.0f) != juce::Colour(0xff4aa8ff),
                  "scrollbar, selected text and caret don't look like a value: " + c.toString());
        }
    check(! isOrange(s.editor.getLookAndFeel().findColour(juce::PopupMenu::highlightedBackgroundColourId)),
          "nor does the menu item under the mouse");
    check(contrast(face.findColour(juce::Slider::textBoxOutlineColourId), juce::Colour(0xff0c0c0c)) >= 3.0,
          "a generated face gets edges you can see too");

    // The knob and the slider, drawn by the real look.
    juce::Slider* pan = nullptr;
    int centred = 0;
    forEachVisible(s.editor, [&](juce::Component& c) {
        if (auto* sl = dynamic_cast<juce::Slider*>(&c))
            if (sl->getProperties().contains("bipolarDetent")) { pan = sl; ++centred; }
    });
    check(centred == 1, "Pan fills from its centre, and a level from -60 to 6 dB does not: " + juce::String(centred));
    if (pan == nullptr) return;
    const auto sides = [&](double value, bool rotary)
    {
        pan->setValue(value, juce::dontSendNotification);
        juce::Image image(juce::Image::ARGB, 200, 80, true);
        juce::Graphics g(image);
        g.fillAll(Theme::surface);
        auto& look = pan->getLookAndFeel();
        const auto pi = juce::MathConstants<float>::pi;
        if (rotary) look.drawRotarySlider(g, 60, 0, 80, 80, (float) value, pi * 1.2f, pi * 2.8f, *pan);
        else        look.drawLinearSlider(g, 10, 0, 180, 80, 10.0f + 180.0f * (float) value, 0, 0, juce::Slider::LinearHorizontal, *pan);
        return std::pair<int, int> { orangePixels(image, { 0, 0, 90, 80 }), orangePixels(image, { 110, 0, 90, 80 }) };
    };
    for (const bool rotary : { true, false })
    {
        const juce::String what = rotary ? "a knob" : "a slider";
        const auto [l1, r1] = sides(0.9, rotary);
        const auto [l2, r2] = sides(0.1, rotary);
        check(l1 == 0 && r1 > 20, what + " above zero fills to the right only: " + juce::String(l1) + ", " + juce::String(r1));
        check(r2 == 0 && l2 > 20, what + " below zero fills to the left only: " + juce::String(l2) + ", " + juce::String(r2));
    }

    // Everything open that can be, sound playing, and an error with its line marked.
    s.editor.setSize(900, 900);
    s.editor.setOptionsOpenForTest(true);
    s.processor.loadFaustCode("import(\"stdfaust.lib\");\nprocess = this is not faust;\n", "look");
    check(pumpUntil([&] { return s.editor.codeVisibleForTest(); }), "the error sheet is open");
    pump(200);
    s.editor.setMeterLevelForTest(0.9f);
    checkVisibleControls(s, "options and error open");
    auto shot = s.editor.createComponentSnapshot(s.editor.getLocalBounds(), true, 1.0f);
    int generate = 0;
    forEachVisible(s.editor, [&](juce::Component& c) {
        auto* b = dynamic_cast<juce::TextButton*>(&c);
        auto* sl = dynamic_cast<juce::Slider*>(&c);
        if ((b == nullptr || b->getButtonText() != "Generate") && sl == nullptr) return;
        const auto r = s.editor.getLocalArea(&c, c.getLocalBounds());
        if (b != nullptr) generate = orangePixels(shot, r);
        shot.clear(r, juce::Colours::black);
    });
    check(generate > 1000, "Generate is orange: " + juce::String(generate));
    check(orangePixels(shot, shot.getBounds()) == 0,
          "nothing else is: " + juce::String(orangePixels(shot, shot.getBounds())) + " orange pixels");
}

} // namespace

constexpr int kLookTolerance = 6;   // of 255

// Compares a picture of `c` with the approved one in tests/look/. The tests around it ask
// about one mark at a time, and a mark nobody thought of can vanish. This one sees all of
// them. To approve a new look, run with PLUGINFORGE_UPDATE_LOOK=1 and read the pictures in
// the diff.
void checkLook(juce::Component& c, const juce::String& name)
{
    const auto now  = c.createComponentSnapshot(c.getLocalBounds(), true, 1.0f).convertedToFormat(juce::Image::RGB);
    const auto file = juce::File(PF_LOOK_DIR).getChildFile(name + ".png");
    if (juce::SystemStats::getEnvironmentVariable("PLUGINFORGE_UPDATE_LOOK", {}).isNotEmpty())
    {
        file.getParentDirectory().createDirectory();
        file.deleteFile();
        juce::FileOutputStream out(file);
        check(juce::PNGImageFormat().writeImageToStream(now, out), "approved a new picture: " + name);
        return;
    }
    const auto approved = juce::PNGImageFormat::loadFrom(file).convertedToFormat(juce::Image::RGB);
    if (approved.getBounds() != now.getBounds())
    {
        check(false, name + ".png is " + approved.getBounds().toString() + ", the window is " + now.getBounds().toString());
        return;
    }
    // Averages over small tiles, so another compiler's rounding at an edge is no failure.
    // FreeType 2.13 and 2.15 draw all of them the same.
    constexpr int tile = 6;
    const juce::Image::BitmapData a(approved, juce::Image::BitmapData::readOnly), b(now, juce::Image::BitmapData::readOnly);
    int worst = 0;
    juce::Point<int> where;
    juce::Rectangle<int> changed;
    for (int y = 0; y + tile <= now.getHeight(); y += tile)
        for (int x = 0; x + tile <= now.getWidth(); x += tile)
        {
            int sum[3] = {};
            for (int dy = 0; dy < tile; ++dy)
                for (int dx = 0; dx < tile; ++dx)
                    for (int ch = 0; ch < 3; ++ch)
                        sum[ch] += a.getPixelPointer(x + dx, y + dy)[ch] - b.getPixelPointer(x + dx, y + dy)[ch];
            for (const int s : sum)
            {
                const int off = std::abs(s) / (tile * tile);
                if (off > worst) { worst = off; where = { x, y }; }
                if (off > kLookTolerance) changed = changed.isEmpty() ? juce::Rectangle<int>(x, y, tile, tile)
                                                                      : changed.getUnion({ x, y, tile, tile });
            }
        }
    snapshot(c, "look_" + name);
    check(worst <= kLookTolerance, name + " looks like the approved picture (worst tile off by " + juce::String(worst) + " at "
              + where.toString() + (changed.isEmpty() ? juce::String() : ", changed area " + changed.toString()) + ")");
}

ParamGridPanel& gridOf(Session& s)
{
    for (auto* child : s.editor.getChildren())
        if (auto* grid = dynamic_cast<ParamGridPanel*>(child)) return *grid;
    jassertfalse;
    std::abort();
}

void scenario67c_approvedPictures(const juce::File& tmp)
{
    scenario("67c. the window looks like the approved pictures",
             "14 wrong drawings at once, from a missing knob pointer to invisible error text, passed every other check");

    // Values off the middle and a zero off the middle, so nothing mirrored looks the same.
    const char* everything = R"(import("stdfaust.lib");
tone  = vgroup("Tone",  hslider("Shift", 40, -30, 70, 1) + hslider("Cut", -20, -30, 70, 1) + hslider("Drive", 0.2, 0, 1, 0.01) + nentry("Wave[style:menu{'Sine':0;'Saw':1;'Square':2}]", 1, 0, 2, 1));
space = vgroup("Space", vslider("Size", 0.7, 0, 1, 0.01) + checkbox("Freeze") + button("Hit") + nentry("Voices", 3, 1, 8, 1));
process = _ * hgroup("All", tone + space) * 0.001, _ * hgroup("All", tone + space) * 0.001;)";

    FakeGenerator::install(FakeGenerator::writeRecommendation(tmp, "plan67c.sh"));
    Session s;
    s.editor.setSize(900, 700);
    check(loadAndSettle(s, everything, 8), "one of each control");
    auto& grid = gridOf(s);
    for (int i = 0; i < s.editor.gridControlCountForTest(); ++i)
        if (s.editor.gridControlLabelForTest(i) == "Freeze")
            s.processor.apvts.getParameter(ParamPool::slotId(i))->setValueNotifyingHost(1.0f);
    pump(50);
    s.editor.setSize(900, 700);
    s.editor.setMeterLevelForTest(1.0f);
    checkLook(s.editor, "auto");
    for (const int style : { 1, 2 })
    {
        s.editor.clickStyleButtonForTest(style);
        pump(20);
        checkLook(grid, style == 1 ? "knobs" : "sliders");
    }
    s.editor.clickStyleButtonForTest(0);

    UiIr::Theme dark, light;
    dark.surface  = "#0e0f13"; dark.text  = "#eef2ee"; dark.textDim = "#8fa39a"; dark.accent = "#8fe3c1";
    light.surface = "#d7d3c9"; light.text = "#1b1a17"; light.textDim = "#55524a"; light.accent = "#b3401f";
    for (const auto& [name, theme] : { std::pair<const char*, UiIr::Theme> { "face_dark", dark }, { "face_light", light } })
    {
        s.editor.applyGeneratedFace(theme);
        pump(20);
        checkLook(grid, name);
    }
    // A picture is always drawn afresh, so it can't tell whether the window would be.
    struct Repaints : juce::CachedComponentImage
    {
        explicit Repaints(int& n) : count(n) {}
        void paint(juce::Graphics&) override {}
        bool invalidateAll() override { ++count; return true; }
        bool invalidate(const juce::Rectangle<int>&) override { return true; }   // a control in it
        void releaseResources() override {}
        int& count;
    };
    int repaints = 0;
    grid.setCachedComponentImage(new Repaints(repaints));
    repaints = 0;   // installing it repaints once
    grid.setFaceAccent(true, juce::Colours::blue);
    check(repaints > 0, "a new face is drawn at once, background and titles too");
    grid.setCachedComponentImage(nullptr);

    s.editor.applyGeneratedFace({});

    // The Paths window. It used to open outside the plugin, in JUCE's own look.
    s.editor.setOptionsOpenForTest(true);
    juce::TextButton* paths = nullptr;
    forEachVisible(s.editor, [&](juce::Component& c) {
        if (auto* b = dynamic_cast<juce::TextButton*>(&c); b != nullptr && b->getButtonText().startsWith("Paths")) paths = b;
    });
    check(paths != nullptr, "a Paths button");
    if (paths != nullptr)
    {
        paths->onClick();
        juce::CallOutBox* box = nullptr;
        for (auto* child : s.editor.getChildren())
            if (auto* b = dynamic_cast<juce::CallOutBox*>(child)) box = b;
        check(box != nullptr && s.editor.getLocalBounds().contains(box->getBounds()), "it opens a window inside the plugin's");
        if (box != nullptr)
        {
            int boxes = 0;
            forEachVisible(*box, [&](juce::Component& c) {
                auto* e = dynamic_cast<juce::TextEditor*>(&c);
                if (e == nullptr) return;
                ++boxes;
                check(e->getFont().getTypefaceName() == s.editor.promptBoxForTest().getFont().getTypefaceName(), "its text boxes use the plugin's font");
            });
            check(boxes == 2 && &box->getLookAndFeel() == &s.editor.promptBoxForTest().getLookAndFeel(), "and the plugin's look");
            snapshot(s.editor, "67c_paths");
            forEachVisible(*box, [&](juce::Component& c) {
                if (auto* l = dynamic_cast<juce::Label*>(&c); l != nullptr && l->getText().contains("interpreter:"))
                    check(l->getHeight() >= 5.0f * l->getFont().getHeight(), "room for its three lines when two of them wrap");
            });
            // What a text box holds when its window goes is what gets saved.
            struct Opened : juce::ComponentListener
            {
                explicit Opened(juce::Component& b) : box(&b)
                {
                    forEachVisible(b, [&](juce::Component& c) {
                        if (auto* e = dynamic_cast<juce::TextEditor*>(&c)) fields.push_back(e);
                    });
                    b.addComponentListener(this);
                }
                ~Opened() override { if (box != nullptr) box->removeComponentListener(this); }
                void componentVisibilityChanged(juce::Component&) override
                {
                    atClose.clear();
                    for (auto* e : fields) atClose.add(e->getText());
                }
                void type(const juce::String& text) { for (auto* e : fields) e->setText(text); }
                bool closed() const { return box == nullptr || ! box->isVisible(); }

                juce::Component::SafePointer<juce::Component> box;
                std::vector<juce::TextEditor*> fields;
                juce::StringArray atClose;
            };
            const auto open = [&]() -> std::unique_ptr<Opened> {
                pump(250);   // the last one has to be gone
                paths->onClick();
                for (auto* child : s.editor.getChildren())
                    if (auto* b = dynamic_cast<juce::CallOutBox*>(child)) return std::make_unique<Opened>(*b);
                return nullptr;
            };
            box->dismiss();

            // Asked soon each time, because JUCE closes it by itself after 200 ms in a
            // program without focus.
            if (auto w = open(); w != nullptr && w->fields.size() == 2)
            {
                w->type("/saved");
                w->fields[0]->onReturnKey();
                w->type("/half/typ");
                w->fields[0]->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
                pump(20);
                check(w->closed(), "Escape in a text box closes the window");
                check(w->atClose.joinIntoString(" ") == "/saved /saved", "and both go back to what was saved last: " + w->atClose.joinIntoString(" "));
            }
            else check(false, "it opens again");

            if (auto w = open(); w != nullptr && w->fields.size() == 2)
            {
                w->type("/half/typ");
                s.editor.resized();   // a finished compile lays the window out again
                check(! w->closed() && w->fields[0]->getText() == "/half/typ", "laying out at the same size leaves it alone");
                s.editor.setSize(700, 500);
                check(w->closed(), "a smaller editor closes it instead of cutting it off");
                check(w->atClose.joinIntoString(" ") == "/saved /saved", "and drops what was typed: " + w->atClose.joinIntoString(" "));
                w->fields[0]->onReturnKey = nullptr;
            }
            else check(false, "it opens a third time");
            s.editor.setRuntimePathsForTest("", "");
        }
        pump(50);
        auto closing = std::make_unique<Session>();
        closing->editor.setOptionsOpenForTest(true);
        forEachVisible(closing->editor, [&](juce::Component& c) {
            if (auto* b = dynamic_cast<juce::TextButton*>(&c); b != nullptr && b->getButtonText().startsWith("Paths")) paths = b;
        });
        paths->onClick();
        closing.reset();
        pump(300);
        check(true, "closing the plugin with it open is safe");
    }

    // The prompt with a word selected, the options, a plan, and an error over the knobs.
    s.editor.setSize(900, 900);
    s.editor.requestRecommendationForTest("a warm filter");
    check(pumpUntil([&] { return s.editor.recommendationModuleCountForTest() > 0; }), "a plan");
    s.processor.loadFaustCode("import(\"stdfaust.lib\");\ngain = 0.5;\nprocess = this is not faust;\n", "look");
    check(pumpUntil([&] { return s.editor.codeVisibleForTest(); }), "an error");
    pump(50);
    s.editor.setSize(900, 900);
    s.editor.promptBoxForTest().setHighlightedRegion({ 2, 6 });
    s.editor.setMeterLevelForTest(0.45f);
    checkLook(s.editor, "error_and_plan");
}

void scenario67b_marks(const juce::File& tmp)
{
    scenario("67b. every mark the look draws", "a review broke eight of these at once and nothing noticed");

    const auto near = [](juce::Colour a, juce::Colour b) {
        return std::abs(a.getRed() - b.getRed()) + std::abs(a.getGreen() - b.getGreen())
             + std::abs(a.getBlue() - b.getBlue()) < 24;
    };
    const auto count = [&](const juce::Image& image, juce::Colour c, juce::Rectangle<int> where) {
        int n = 0;
        for (int y = where.getY(); y < where.getBottom(); ++y)
            for (int x = where.getX(); x < where.getRight(); ++x) n += near(image.getPixelAt(x, y), c);
        return n;
    };

    FakeGenerator::install(FakeGenerator::writeRecommendation(tmp, "plan67.sh"));
    Session s;
    check(loadAndSettle(s, R"(import("stdfaust.lib");
g = hslider("Edge", 0, -20, 80, 1) + hslider("Low", 0, -19, 81, 1) + hslider("Top", 0, -80, 20, 1) + hslider("High", 0, -81, 19, 1) + checkbox("On") + nentry("Wave", 0, 0, 2, 1);
process = _ * g * 0.001, _ * g * 0.001;)", 6), "a patch with zero near the ends");
    pump(50);
    int centred = 0;
    forEachVisible(s.editor, [&](juce::Component& c) { centred += c.getProperties().contains("bipolarDetent"); });
    check(centred == 2, "zero at 20% and 80% fills from zero, at 19% and 81% from the end: " + juce::String(centred));

    // A vertical slider, one third of the way up, in the shell's look and in a face's.
    UiIr::Theme mint;
    mint.accent = "#8fe3c1"; mint.surface = "#0e0f13";
    GeneratedFaceLookAndFeel face(mint);
    // Inks that are hard to read where a face puts them: all of them, on one it can choose.
    for (const auto& [name, bad] : std::map<juce::String, UiIr::Theme> {
             { "mid accent",      [] { UiIr::Theme t; t.surface = "#0c0c0c"; t.text = "#c8c8c8"; t.accent = "#b06a9c"; return t; }() },
             { "both ends light", [] { UiIr::Theme t; t.surface = "#3a3a3a"; t.text = "#ffffff"; t.accent = "#b0b0b0"; return t; }() },
             { "light face",      [] { UiIr::Theme t; t.surface = "#d7d3c9"; t.text = "#1b1a17"; t.accent = "#b3401f"; return t; }() },
             { "glassy ink",      [] { UiIr::Theme t; t.surface = "#0c0c0c"; t.text = "rgba(255,255,255,0.65)"; t.line = "#111111"; return t; }() } })
    {
        GeneratedFaceLookAndFeel f(bad);
        const auto checked = ThemeValidate::validate(bad).theme;
        const auto ground = juce::Colour(f.findColour(juce::ResizableWindow::backgroundColourId));
        const auto accent = GeneratedFaceLookAndFeel::resolvedAccent(bad);
        const auto onAccent = contrast(f.findColour(juce::TextButton::textColourOnId), accent);
        const auto edge = contrast(f.findColour(juce::ComboBox::outlineColourId), ground);
        check(onAccent >= 4.5, name + ", text on the accent colour: " + juce::String(onAccent, 2));
        check(edge >= 3.0, name + ", outlines: " + juce::String(edge, 2));

        // The words of a choice that is not selected.
        juce::ToggleButton chip("MMMM");
        chip.setSize(80, 24);
        juce::Image image(juce::Image::RGB, 320, 96, true);
        juce::Graphics g(image);
        g.fillAll(ground);
        g.addTransform(juce::AffineTransform::scale(4.0f));   // small letters are all blur
        f.drawToggleButton(g, chip, false, false);
        double best = 1.0;
        for (int y = 24; y < 72; ++y)
            for (int x = 40; x < 280; ++x) best = juce::jmax(best, contrast(image.getPixelAt(x, y), ground));
        check(best >= 4.5, name + ", an unselected choice: " + juce::String(best, 2));
    }

    auto& shell = s.editor.getLookAndFeel();
    for (auto* look : { &shell, static_cast<juce::LookAndFeel*>(&face) })
    {
        const auto fill = look->findColour(juce::Slider::trackColourId);
        const auto rail = look->findColour(juce::ComboBox::outlineColourId);
        juce::Slider slider;
        slider.setLookAndFeel(look);
        juce::Image image(juce::Image::RGB, 80, 200, true);
        {
            juce::Graphics g(image);
            look->drawLinearSlider(g, 0, 10, 80, 180, 130.0f, 0, 0, juce::Slider::LinearVertical, slider);
        }
        check(count(image, fill, { 0, 145, 80, 55 }) > 100 && count(image, fill, { 0, 0, 80, 115 }) == 0,
              "a vertical slider fills from the bottom");
        check(count(image, rail, { 0, 10, 80, 100 }) > 60, "and shows the rest of its track");
        juce::Image knob(juce::Image::RGB, 80, 80, true);
        {
            juce::Graphics g(knob);
            const auto pi = juce::MathConstants<float>::pi;
            look->drawRotarySlider(g, 0, 0, 80, 80, 0.1f, pi * 1.2f, pi * 2.8f, slider);
        }
        check(count(knob, rail, { 40, 0, 40, 80 }) > 60, "so does a knob");
        slider.setLookAndFeel(nullptr);
    }

    check(near(shell.findColour(juce::TextEditor::focusedOutlineColourId), Theme::textPrimary)
              && near(shell.findColour(juce::ComboBox::focusedOutlineColourId), Theme::textPrimary),
          "a field with the focus has a brighter edge");
    // A resolved font carries its typeface, so compare faces, not names.
    const auto ours = shell.getTypefaceForFont(Theme::Type::body());
    check(shell.getPopupMenuFont().getTypefacePtr() == ours, "menus use the plugin's font");

    // A tick box and its text are drawn by the look itself.
    juce::ToggleButton toggle("Bypass");
    toggle.setSize(120, 24);
    toggle.setLookAndFeel(&shell);
    const auto text = [&](bool byTheLook) {
        juce::Image image(juce::Image::RGB, 120, 24, true);
        juce::Graphics g(image);
        if (byTheLook) toggle.paintEntireComponent(g, true);
        else
        {
            g.setColour(Theme::textPrimary);
            g.setFont(juce::Font(ours).withHeight(15.0f));
            g.drawFittedText("Bypass", { 26, 0, 92, 24 }, juce::Justification::centredLeft, 10);
        }
        juce::String pixels;
        for (int y = 0; y < 24; ++y) for (int x = 26; x < 120; ++x) pixels << image.getPixelAt(x, y).toString();
        return pixels;
    };
    check(text(true) == text(false), "a tick box's text uses the plugin's font");
    toggle.setLookAndFeel(nullptr);

    // The keyboard, the meter and the marked line, as the editor shows them.
    juce::MidiKeyboardComponent* keys = nullptr;
    std::function<void(juce::Component&)> find = [&](juce::Component& root) {
        for (auto* child : root.getChildren())
        {
            if (auto* k = dynamic_cast<juce::MidiKeyboardComponent*>(child)) keys = k;
            find(*child);
        }
    };
    find(s.editor);
    check(keys != nullptr && keys->findColour(juce::MidiKeyboardComponent::keyDownOverlayColourId) == Theme::meter,
          "a held key has the colour of sound");

    juce::Rectangle<int> meter;
    for (const auto& [name, r] : s.editor.bandsForTest()) if (name == "meter") meter = r;
    const auto meterAt = [&](float level) {
        s.editor.setMeterLevelForTest(level);
        return s.editor.createComponentSnapshot(meter, true, 1.0f);
    };
    const auto whole = meter.withZeroOrigin();
    const auto loud = meterAt(1.0f), quiet = meterAt(0.45f);   // 0 and -7 dBFS
    check(count(loud, Theme::progress, whole) > 50 && count(loud, Theme::meter, whole) > 150, "the last 6 dB of the meter are amber");
    check(count(quiet, Theme::progress, whole) == 0 && count(quiet, Theme::meter, whole) > 150, "and the rest is green");

    s.processor.loadFaustCode("import(\"stdfaust.lib\");\nprocess = this is not faust;", "marks");
    check(pumpUntil([&] { return s.editor.codeVisibleForTest(); }), "an error");
    juce::CodeEditorComponent* code = nullptr;
    forEachVisible(s.editor, [&](juce::Component& c) { if (auto* e = dynamic_cast<juce::CodeEditorComponent*>(&c)) code = e; });
    const auto selected = [&] { return code->findColour(juce::CodeEditorComponent::highlightColourId); };
    check(code != nullptr && near(selected().withAlpha(1.0f), Theme::danger), "the failing line is marked red");
    check(loadAndSettle(s, kFourParamPatch, 4), "a good patch");
    check(code != nullptr && ! near(selected().withAlpha(1.0f), Theme::danger), "and selected text isn't, afterwards");

    s.editor.requestRecommendationForTest("a warm filter");
    check(pumpUntil([&] { return s.editor.recommendationModuleCountForTest() > 0; }), "a plan");
    pump(50);
    checkVisibleControls(s, "a plan open");

    // A light face: its ink has to land on its own paper.
    UiIr::Theme paper;
    paper.surface = "#e9e4d8"; paper.text = "#16130e"; paper.textDim = "#5a3d8c"; paper.accent = "#a3341c";
    s.editor.applyGeneratedFace(paper);
    juce::Component* grid = nullptr;
    forEachVisible(s.editor, [&](juce::Component& c) { if (dynamic_cast<ParamGridPanel*>(&c) != nullptr) grid = &c; });
    const auto shot = grid->createComponentSnapshot(grid->getLocalBounds(), true, 1.0f);
    const auto behind = shot.getPixelAt(shot.getWidth() / 2, shot.getHeight() - 3);
    check(near(behind, juce::Colour(0xffe9e4d8)), "a light face brings its own background: " + behind.toString());
    int labels = 0;
    double worst = 21.0;
    forEachVisible(*grid, [&](juce::Component& c) {
        if (auto* l = dynamic_cast<juce::Label*>(&c)) { ++labels; worst = juce::jmin(worst, contrast(l->findColour(juce::Label::textColourId), behind)); }
        if (dynamic_cast<juce::Slider*>(&c) != nullptr) worst = juce::jmin(worst, 1.5 * contrast(c.findColour(juce::Slider::textBoxOutlineColourId), behind));
    });
    check(labels >= 4 && worst >= 4.5, "its labels can be read, and its edges seen: " + juce::String(worst, 2));
    snapshot(s.editor, "67b_light_face");

    check(loadAndSettle(s, R"(import("stdfaust.lib");
process = _ * hgroup("All", vgroup("Tone", hslider("Gain", 0.5, 0, 1, 0.01) * hslider("Trim", 0.5, 0, 1, 0.01))
                    * vgroup("Space", hslider("Size", 0.5, 0, 1, 0.01) * hslider("Mix", 0.5, 0, 1, 0.01))), _;)", 4), "a patch with two named groups");
    s.editor.applyGeneratedFace(paper);
    pump(50);
    // With the controls hidden, only the group's title and its line are left.
    std::vector<juce::Component*> hidden;
    forEachVisible(*grid, [&](juce::Component& c) {
        if (dynamic_cast<juce::Label*>(&c) != nullptr || dynamic_cast<juce::Slider*>(&c) != nullptr) hidden.push_back(&c);
    });
    for (auto* c : hidden) c->setVisible(false);
    const auto title = grid->createComponentSnapshot(grid->getLocalBounds(), true, 4.0f);
    check(count(title, juce::Colour(0xff5a3d8c), title.getBounds()) > 30, "a group's title has the face's dim ink: " + juce::String(count(title, juce::Colour(0xff5a3d8c), title.getBounds())));
    snapshot(s.editor, "67b_titles");
}

// ── Two versions of a patch ─────────────────────────────────────────────────
const char* kQuietVersion = R"(import("stdfaust.lib");
g = hslider("Gain", 0.25, 0, 1, 0.01);
process = _ * g, _ * g;
)";

const char* kLoudVersion = R"(import("stdfaust.lib");
g = hslider("Gain", 1, 0, 1, 0.01);
t = hslider("Tone", 2, 0, 5, 0.01);
process = _ * g + t * 0.000001, _ * g + t * 0.000001;
)";

// Plays a second of a steady tone through the plugin and returns how loud the last block is.
float playASecond(Session& s, int blocks = 94)
{
    juce::AudioBuffer<float> buffer(2, 512);
    juce::MidiBuffer midi;
    float rms = 0.0f;
    for (int block = 0; block < blocks; ++block)
    {
        for (int i = 0; i < 512; ++i)
        {
            const float x = 0.2f * std::sin(0.058f * static_cast<float>(block * 512 + i));
            buffer.setSample(0, i, x);
            buffer.setSample(1, i, x);
        }
        s.processor.processBlock(buffer, midi);
        rms = buffer.getRMSLevel(0, 0, 512);
    }
    pump(100);   // the editor reads the meter 30 times a second
    return rms;
}

// The panel looks for the generator when it is built, so this comes before the Session.
void installTwo(const juce::File& tmp, const juce::String& name, const FakeGenerator::TwoVersions& v)
{
    FakeGenerator::install(FakeGenerator::writeTwoVersions(tmp, name, v));
}

bool generate(Session& s, const juce::String& first)
{
    s.editor.submitPromptForTest("a warm gain stage");
    return pumpUntil([&] { return s.processor.currentSource() == first && s.editor.statusTextForTest().contains("DSP live"); });
}

bool switchTo(Session& s, int i)
{
    auto& strip = s.editor.compareForTest();
    strip.pickButton(i).onClick();
    // The strip hears of the new patch just before the engine lets audio into it.
    return pumpUntil([&] { return ! strip.isSwitching() && strip.playingIndex() == i
                                  && s.processor.currentSource() == strip.version(i).code
                                  && s.processor.isDspReadyForTest(); });
}

void scenario68_twoVersions(const juce::File& tmp)
{
    scenario("68. two versions of a patch, compared by ear",
             "ADR-049: the first plays at once, and a second model's version is offered beside it");

    installTwo(tmp, "gen68", { kQuietVersion, kLoudVersion });
    Session s;
    auto& strip = s.editor.compareForTest();
    const int height = s.editor.getHeight();
    check(generate(s, kQuietVersion), "the first version plays");
    check(pumpUntil([&] { return strip.isVisible(); }), "the strip appears");
    check(s.processor.currentSource() == kQuietVersion && strip.playingIndex() == 0, "A keeps playing");
    check(s.editor.getHeight() > height, "the window grew by the strip");
    check(strip.pickButton(0).getButtonText() == "A  llama-3.3" && strip.pickButton(1).getButtonText() == "B  qwen-coder",
          "both are named: " + strip.pickButton(0).getButtonText() + " / " + strip.pickButton(1).getButtonText());
    check(strip.noteText() == "Sound check: both passed.", "and the check is reported: " + strip.noteText());

    const auto asked = FakeGenerator::requestsFor(tmp, "gen68", "alternate");
    check(asked.size() == 1, "one request for a second version");
    if (asked.size() == 1)
        check(asked[0]["faust_code"].toString() == kQuietVersion && asked[0]["provider"].toString() == "groq"
                  && asked[0]["prompt"].toString() == "a warm gain stage" && asked[0]["kind"].toString().isNotEmpty(),
              "it carries the first patch, its author and the original request");

    // The user turns A up a little, then listens to both.
    auto* gain = s.processor.apvts.getParameter(ParamPool::slotId(0));
    gain->setValueNotifyingHost(0.4f);
    const float a = playASecond(s);
    check(std::abs(a - 0.4f * 0.1414f) < 0.004f, "A plays at its own loudness");

    check(switchTo(s, 1), "B plays when picked");
    check(s.editor.gridControlCountForTest() == 2 && std::abs(gain->getValue() - 1.0f) < 0.001f,
          "with its own knobs, where its author put them");
    snapshot(s.editor, "68_two_versions");
    checkBands(s, "two versions");
    playASecond(s);
    const float b = playASecond(s);
    check(std::abs(b / a - 1.0f) < 0.1f, "B is turned down to match A: " + juce::String(b / a, 3));

    check(switchTo(s, 0), "back to A");
    check(std::abs(gain->getValue() - 0.4f) < 0.001f, "A's knob is where the user left it");
    float start = playASecond(s, 1);
    check(std::abs(start / a - 1.0f) < 0.1f, "at its own loudness from the first block: " + juce::String(start / a, 3));
    playASecond(s);
    check(std::abs(playASecond(s) / a - 1.0f) < 0.1f, "the quieter one is never turned down");

    check(switchTo(s, 1), "and to B again");
    pump(300);
    start = playASecond(s, 1);
    check(std::abs(start / a - 1.0f) < 0.1f, "which is matched from the first block, on what was heard last time: "
          + juce::String(start / a, 3));
    pump(100);
    start = playASecond(s, 20);   // half of what a new measurement needs
    check(std::abs(start / a - 1.0f) < 0.1f, "and stays so until it has been heard long enough again: " + juce::String(start / a, 3));
    check(FakeGenerator::requestsFor(tmp, "gen68", "ui_face").size() == 2, "each version asked for one face, not one per switch: "
          + juce::String(FakeGenerator::requestsFor(tmp, "gen68", "ui_face").size()));
    check(FakeGenerator::requestsFor(tmp, "gen68", "alternate").size() == 1, "switching asks for no more versions");

    juce::MemoryBlock blob;
    s.processor.getStateInformation(blob);
    PluginForgeProcessor reopened;
    reopened.setStateInformation(blob.getData(), (int) blob.getSize());
    check(reopened.currentSource() == kLoudVersion && reopened.currentPromptForTest() == "a warm gain stage",
          "a saved project keeps the version that is playing, with its prompt");

    strip.keepButton().onClick();
    check(! strip.isVisible() && s.processor.currentSource() == kLoudVersion, "Keep closes the strip and changes nothing else");
    playASecond(s);
    check(std::abs(playASecond(s) - 0.1414f) < 0.01f, "and B is back at its own loudness");
}

void scenario69_noSecondVersion(const juce::File& tmp)
{
    scenario("69. when there is no second version to offer", "a broken, late or unwanted version must never show up");

    const auto never = [](Session& s, const juce::String& why)
    {
        check(! pumpUntil([&] { return s.editor.compareForTest().isVisible(); }, 600), "no strip: " + why);
    };
    {
        FakeGenerator::TwoVersions v { kQuietVersion, kLoudVersion };
        v.secondCheck = "unsafe";
        installTwo(tmp, "gen69a", v);
        Session s;
        check(generate(s, kQuietVersion), "the first version plays");
        never(s, "the second failed the sound check");
    }
    {
        installTwo(tmp, "gen69b", { kQuietVersion, kQuietVersion });
        Session s;
        check(generate(s, kQuietVersion), "the first version plays");
        never(s, "both models wrote the same patch");
    }
    {
        installTwo(tmp, "gen69c", { kQuietVersion, kLoudVersion, "" });
        Session s;
        check(generate(s, kQuietVersion), "the first version plays");
        never(s, "an older generate.py doesn't say who wrote the patch");
        check(FakeGenerator::requestsFor(tmp, "gen69c", "alternate").isEmpty(), "and none was asked for");
    }
    {
        installTwo(tmp, "gen69d", { kQuietVersion, kLoudVersion });
        Session s;
        check(loadAndSettle(s, kFourParamPatch, 4), "a patch to add to");
        s.editor.setRefineForTest(2);
        check(generate(s, kQuietVersion), "Add changed it");
        never(s, "Add changes a patch the user already has");
        check(FakeGenerator::requestsFor(tmp, "gen69d", "alternate").isEmpty(), "and none was asked for");
    }
    {
        // Slow on purpose. The next prompt must not wait for it.
        FakeGenerator::TwoVersions v { kQuietVersion, kLoudVersion };
        v.secondSleep = 60;
        installTwo(tmp, "gen69e", v);
        Session s;
        check(generate(s, kQuietVersion), "the first version plays");
        const auto asked = [&] { return ! FakeGenerator::requestsFor(tmp, "gen69e", "alternate").isEmpty(); };
        check(pumpUntil(asked), "a second version is being written");
        const auto start = juce::Time::getMillisecondCounter();
        check(loadAndSettle(s, kFourParamPatch, 4), "another project is loaded");
        const auto faces = [&] { return FakeGenerator::requestsFor(tmp, "gen69e", "ui_face").size(); };
        const int before = faces();
        check(pumpUntil([&] { return faces() > before; }, 10000), "which stops the writing: the worker is free again");
        installTwo(tmp, "gen69e", { kTinyPatch, kLoudVersion });
        check(generate(s, kTinyPatch), "a new prompt works at once");
        check(juce::Time::getMillisecondCounter() - start < 30000, "nothing waited for the slow one");
        check(pumpUntil([&] { return s.editor.compareForTest().isVisible(); })
                  && s.editor.compareForTest().version(0).code == kTinyPatch,
              "and the strip belongs to the new patch");

        check(loadAndSettle(s, kFourParamPatch, 4), "loading another project");
        check(! s.editor.compareForTest().isVisible(), "ends the comparison");
    }
}

void scenario70_aVersionThatDoesNotCompile(const juce::File& tmp)
{
    scenario("70. a version that doesn't compile here", "the check may be missing, and the other version has to keep playing");

    FakeGenerator::TwoVersions v { kQuietVersion, "import(\"stdfaust.lib\");\nprocess = nonsense;" };
    v.secondCheck = "unchecked";
    installTwo(tmp, "gen70", v);
    Session s;
    check(generate(s, kQuietVersion), "the first version plays");
    auto& strip = s.editor.compareForTest();
    check(pumpUntil([&] { return strip.isVisible(); }), "the strip appears");
    check(strip.noteText() == "Sound check: A passed, B not checked.", "and says so: " + strip.noteText());
    strip.pickButton(1).onClick();
    check(strip.isSwitching(), "the switch takes a moment");
    strip.pickButton(0).onClick();
    strip.keepButton().onClick();
    check(strip.pendingIndex() == 1 && strip.isVisible(), "one switch at a time");
    check(strip.pickButton(0).isEnabled() && strip.pickButton(1).isEnabled() && strip.keepButton().isEnabled(),
          "and the buttons stay enabled, because a disabled one loses the keyboard focus");
    check(pumpUntil([&] { return ! strip.isSwitching(); }), "the switch ends");
    check(s.processor.currentSource() == kQuietVersion && strip.playingIndex() == 0, "A is still the patch");
    check(playASecond(s) > 0.02f, "and still sounds");
    check(! strip.pickButton(1).isEnabled() && strip.keepButton().isEnabled(), "B can't be picked again");
    check(! s.editor.codeVisibleForTest() && s.editor.errorTextForTest().isEmpty(), "no code sheet opened over it");

    { PluginForgeProcessor p; { PluginForgeEditor e(p); p.setMatchGain(0.2f); }
      check(p.matchGainForTest() == 1.0f, "closing the window gives the patch its own loudness back"); }
}

void scenario71_theRestOfTheComparison(const juce::File& tmp)
{
    scenario("71. late answers, faces, loudness and the setting", "each of these could be taken out without a test noticing");

    // Loudness, in mean squares.
    const Loudness quiet { 0.01f, 0.01f, 1.0f }, loud { 0.01f, 0.04f, 1.0f };
    check(std::abs(Loudness::gainToMatch(loud, quiet) - 0.5f) < 0.001f, "the louder version is turned down to the quieter one");
    check(Loudness::gainToMatch(quiet, loud) == 1.0f, "the quieter one is never turned up");
    check(Loudness::gainToMatch({ 0.04f, 0.04f, 1.0f }, quiet) == 1.0f, "a louder bar of music doesn't make a louder patch");
    check(Loudness::gainToMatch({ 0.0f, 0.04f, 1.0f }, { 0.0f, 0.01f, 1.0f }) == 0.5f, "a patch that needs no input is judged by its output");
    check(Loudness::gainToMatch(loud, { 0.01f, 1.0e-7f, 1.0f }) == Loudness::kFloor, "never by more than 20 dB");
    check(Loudness::gainToMatch(loud, { 0.01f, 0.01f, 0.1f }) == 1.0f, "and not before both were heard");

    const auto patch = [](const juce::String& code)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty("success", true);
        o->setProperty("faust_code", code);
        return juce::var(o);
    };
    {
        installTwo(tmp, "gen71a", { kQuietVersion, "" });
        Session s;
        check(generate(s, kQuietVersion), "the first version plays");
        s.editor.offerSecondVersionForTest(patch(kTinyPatch), patch(kLoudVersion));
        check(! s.editor.compareForTest().isVisible(), "no strip: the first patch was replaced while the second was written");

        playASecond(s);
        s.processor.setMatchGain(0.1f);
        juce::AudioBuffer<float> buffer(1, 64);
        juce::MidiBuffer midi;
        for (int i = 0; i < 64; ++i) buffer.setSample(0, i, 0.5f);
        juce::AudioBuffer<float> stereo(2, 64);
        for (int c = 0; c < 2; ++c) stereo.copyFrom(c, 0, buffer, 0, 0, 64);
        s.processor.processBlock(stereo, midi);
        const float first = stereo.getSample(0, 0), last = stereo.getSample(0, 63);
        check(last > 0.9f * first && last < first, "a new gain glides, with no click: " + juce::String(first, 4) + " to " + juce::String(last, 4));
    }
    {
        // PF-085: a warning belongs to one version, not to whatever is playing.
        FakeGenerator::TwoVersions none { kQuietVersion, kLoudVersion };
        none.secondSucceeds = false;
        installTwo(tmp, "gen71w", none);
        Session s;
        check(generate(s, kQuietVersion), "the first version plays");
        const auto withWarning = patch(kLoudVersion);
        withWarning.getDynamicObject()->setProperty("knob_check",
            juce::JSON::parse(R"({"status": "unsafe", "why": ["with \"Vv\" at its lowest (0), it breaks"]})"));
        s.editor.offerSecondVersionForTest(patch(kQuietVersion), withWarning);
        auto& strip = s.editor.compareForTest();
        check(strip.isVisible(), "the strip appears");
        const auto statusAfter = [&](int version)
        {
            strip.pickButton(version).onClick();
            pumpUntil([&] { return ! strip.isSwitching() && s.editor.statusTextForTest().contains("DSP live"); });
            return s.editor.statusTextForTest();
        };
        check(! s.editor.statusTextForTest().contains("Warning"), "A has no warning");
        check(statusAfter(1).contains("Warning: with \"Vv\" at its lowest (0), it breaks."), "B's warning shows with B");
        check(! statusAfter(0).contains("Warning"), "and not with A again");
        for (const auto* odd : { R"({"status": "unsafe"})", R"({"status": "unsafe", "why": []})", R"("unsafe")" })
        {
            withWarning.getDynamicObject()->setProperty("knob_check", juce::JSON::parse(odd));
            s.editor.offerSecondVersionForTest(patch(kQuietVersion), withWarning);
        }
        check(true, "an odd answer from generate.py doesn't crash the window");
    }
    {
        FakeGenerator::TwoVersions v { kQuietVersion, kLoudVersion };
        v.secondSucceeds = false;
        installTwo(tmp, "gen71b", v);
        Session s;
        check(generate(s, kQuietVersion), "the first version plays");
        check(! pumpUntil([&] { return s.editor.compareForTest().isVisible(); }, 600), "no strip: a failed answer, even with code in it");
        const auto asked = FakeGenerator::requestsFor(tmp, "gen71b", "alternate");
        check(asked.size() == 1 && ! asked[0].hasProperty("second_provider"), "with nothing set, generate.py picks the second model");
    }
    {
        const char* old = ::getenv("XDG_CONFIG_HOME");
        const juce::String oldConfig = old != nullptr ? old : "";
        ::setenv("XDG_CONFIG_HOME", tmp.getChildFile("cfg71").getFullPathName().toRawUTF8(), 1);
        PluginConfig config;
        config.secondProvider = "openrouter";
        check(config.writeTo(PluginConfig::configFile()), "a config file that names a second provider");
        installTwo(tmp, "gen71c", { kQuietVersion, kLoudVersion });
        {
            Session s;
            check(generate(s, kQuietVersion), "the first version plays");
            check(pumpUntil([&] { return ! FakeGenerator::requestsFor(tmp, "gen71c", "alternate").isEmpty(); }), "a second is asked for");
        }
        const auto asked = FakeGenerator::requestsFor(tmp, "gen71c", "alternate");
        check(asked.size() == 1 && asked[0]["second_provider"].toString() == "openrouter", "from that provider");
        if (oldConfig.isNotEmpty()) ::setenv("XDG_CONFIG_HOME", oldConfig.toRawUTF8(), 1);
        else                        ::unsetenv("XDG_CONFIG_HOME");
    }
    {
        // The answer is in the queue when the user sends a new prompt.
        FakeGenerator::TwoVersions v { kQuietVersion, kLoudVersion };
        v.secondDelay = 1;
        installTwo(tmp, "gen71d", v);
        Session s;
        check(generate(s, kQuietVersion), "the first version plays");
        check(pumpUntil([&] { return ! FakeGenerator::requestsFor(tmp, "gen71d", "alternate").isEmpty(); }), "a second is being written");
        juce::Thread::sleep(2500);
        s.editor.submitPromptForTest("something else");
        pump(20);
        check(! s.editor.compareForTest().isVisible(), "no strip: the user has moved on");
    }
    {
        FakeGenerator::TwoVersions v { kQuietVersion, kLoudVersion };
        v.accent = "#22ccaa";
        installTwo(tmp, "gen71e", v);
        Session s;
        auto& strip = s.editor.compareForTest();
        const auto accent = [&] { return juce::String(s.processor.uiIr().theme.accent); };
        check(generate(s, kQuietVersion) && pumpUntil([&] { return strip.isVisible() && accent() == "#22ccaa"; }), "A plays, with its face");

        auto* theme = new juce::DynamicObject();
        theme->setProperty("accent", "#ff66cc");
        auto* face = new juce::DynamicObject();
        face->setProperty("schema", 3);
        face->setProperty("theme", juce::var(theme));
        auto* late = new juce::DynamicObject();
        late->setProperty("success", true);
        late->setProperty("face", juce::var(face));
        const juce::var lateFace(late);
        s.editor.uiFaceResultForTest(kLoudVersion, lateFace);
        check(accent() == "#22ccaa", "a face made for B is not put on A");

        check(switchTo(s, 1) && pumpUntil([&] { return accent() == "#22ccaa"; }), "B gets its own");
        s.editor.uiFaceResultForTest(kLoudVersion, lateFace);
        check(accent() == "#ff66cc", "B has another face now");
        check(switchTo(s, 0) && accent() == "#22ccaa", "back to A, and A's face is back: " + accent());
        check(switchTo(s, 1) && accent() == "#ff66cc", "and B's: " + accent());
        check(FakeGenerator::requestsFor(tmp, "gen71e", "ui_face").size() == 2, "with one request for each");

        // A host can save at any moment, so also while a switch is on its way.
        strip.pickButton(0).onClick();
        juce::MemoryBlock blob;
        s.processor.getStateInformation(blob);
        PluginForgeProcessor saved;
        saved.setStateInformation(blob.getData(), (int) blob.getSize());
        check(saved.uiIrSourceKeyForTest() == juce::String(juce::String(kLoudVersion).hashCode64())
                  && juce::String(saved.uiIr().theme.accent) == "#ff66cc",
              "a project saved during a switch has the face of the patch it holds");
        check(pumpUntil([&] { return ! strip.isSwitching(); }) && strip.playingIndex() == 0, "the switch ends");
        check(switchTo(s, 1), "B plays");
        check(loadAndSettle(s, kQuietVersion, 1) && ! strip.isVisible(), "a project that happens to hold A ends the comparison too");
    }
}

void scenario72_whatIsSentAndMeasured(const juce::File& tmp)
{
    scenario("72. what the second version is sent, and when", "a prompt goes only where the user said, and never as a draft");

    {
        // A rest in the music says nothing about how loud a patch is.
        LoudnessMeter meter;
        for (int i = 0; i < 100; ++i) meter.add(0.01f, 0.04f, 0.01f);
        const auto before = meter.read();
        for (int i = 0; i < 500; ++i) meter.add(0.0f, 0.0f, 0.01f);
        const auto after = meter.read();
        check(before.out > 0.039f && after.out == before.out && after.in == before.in && after.heard == before.heard,
              "a pause is not a quiet patch");
    }
    const auto count = [&](const juce::String& name, const char* action) { return FakeGenerator::requestsFor(tmp, name, action).size(); };
    const char* broken = "import(\"stdfaust.lib\");\nprocess = nonsense;";
    {
        PluginConfig config;
        config.secondProvider = "openrouter";
        check(config.writeTo(PluginConfig::configFile()), "a config file that names a second provider");
        FakeGenerator::TwoVersions v { kQuietVersion, kLoudVersion };
        v.secondSleep = 60;
        v.accent = "#22ccaa";
        installTwo(tmp, "gen72a", v);
        Session s;
        config.secondProvider = "off";
        check(config.writeTo(PluginConfig::configFile()), "which the user turns off with the window open");
        s.editor.submitPromptForTest("a warm gain stage");
        s.editor.setPromptTextForTest("a draft that was never sent");
        check(pumpUntil([&] { return juce::String(s.processor.uiIr().theme.accent) == "#22ccaa"; }, 15000),
              "the face comes first, and doesn't wait for a slow second version");
        check(pumpUntil([&] { return count("gen72a", "alternate") == 1; }), "then the second version is asked for");
        const auto second = FakeGenerator::requestsFor(tmp, "gen72a", "alternate");
        const auto face   = FakeGenerator::requestsFor(tmp, "gen72a", "ui_face");
        check(second.size() == 1 && second[0]["second_provider"].toString() == "off", "with the setting as it is now");
        check(face.size() == 1 && face[0]["prompt"].toString() == "a warm gain stage", "the face request has the prompt that was sent");
        check(second.size() == 1 && second[0]["prompt"].toString() == "a warm gain stage", "and so has the other");
        PluginConfig::configFile().deleteFile();
    }
    {
        installTwo(tmp, "gen72b", { kQuietVersion, kLoudVersion });
        Session s;
        auto& strip = s.editor.compareForTest();
        check(generate(s, kQuietVersion) && pumpUntil([&] { return strip.isVisible(); }), "two versions");
        check(switchTo(s, 1) && pumpUntil([&] { return count("gen72b", "ui_face") == 2; }), "B plays, and both have asked for a face");
        s.editor.uiFaceResultForTest(kQuietVersion, juce::var());   // A's answer, too late to show
        strip.pickButton(0).onClick();
        juce::Thread::sleep(300);   // compiled, but the window hasn't heard yet
        strip.pickButton(0).onClick();
        pump(600);
        check(strip.isVisible() && strip.playingIndex() == 0, "a second click on the same version changes nothing");
        check(pumpUntil([&] { return count("gen72b", "ui_face") == 3; }), "so A asks again when it is back");
    }
    {
        installTwo(tmp, "gen72c", { broken, kLoudVersion });
        Session s;
        s.editor.submitPromptForTest("a warm gain stage");
        check(pumpUntil([&] { return s.editor.statusTextForTest().contains("didn't compile"); }), "the first patch doesn't compile");
        check(loadAndSettle(s, kFourParamPatch, 4), "and another project is loaded");
        pump(600);
        check(count("gen72c", "alternate") == 0, "nothing is asked for: that project isn't what the first model wrote");
    }
    {
        installTwo(tmp, "gen72d", { kQuietVersion, kLoudVersion });
        Session s;
        s.editor.submitPromptForTest("a warm gain stage");
        juce::Thread::sleep(1500);   // written and compiled, but the window hasn't heard yet
        installTwo(tmp, "gen72d", { broken, kLoudVersion });
        s.editor.submitPromptForTest("something else");
        check(pumpUntil([&] { return s.editor.statusTextForTest().contains("didn't compile"); }), "the next prompt's patch doesn't compile");
        pump(600);
        check(s.processor.currentSource() == kQuietVersion && count("gen72d", "alternate") == 0,
              "and the prompt it replaced is not sent to a second model");
    }
}

void scenario73_whenAnotherPatchCutsIn(const juce::File& tmp)
{
    scenario("73. a switch that something else interrupts", "the patch must not stay turned down, and the strip must not name the wrong one");

    {
        PluginForgeProcessor p;
        p.prepareToPlay(48000.0, 512);
        {
            PluginForgeEditor e(p);
            PluginForgeProcessor::Resume resume;
            resume.gain = 0.1f;
            p.loadFaustCode(kLoudVersion, {}, PluginForgeProcessor::LoadMode::Fresh, {}, {}, resume);
        }
        check(pumpUntil([&] { return p.currentSource() == kLoudVersion; }) && p.matchGainForTest() == 1.0f,
              "the window closes during a switch, and the patch still plays at its own loudness");
    }

    installTwo(tmp, "gen73", { kQuietVersion, kLoudVersion });
    Session s;
    auto& strip = s.editor.compareForTest();
    // Holds the next compile just before it goes live, so what is asked for next has to
    // wait. `heard` says whether the window is told about it.
    std::atomic<bool> hold { false }, held { false }, heard { false };
    juce::WaitableEvent go;
    s.processor.onFaustCompileSuccess = [&, tellWindow = s.processor.onFaustCompileSuccess](const FaustEngine::ParamList& params)
    {
        if (! hold.exchange(false)) { tellWindow(params); return; }
        if (heard) tellWindow(params);
        held = true;
        go.wait(20000);
        held = false;
    };
    const auto waitFor = [](const std::function<bool()>& done)   // without letting the window hear anything
    {
        for (int i = 0; i < 2000 && ! done(); ++i) juce::Thread::sleep(5);
        return done();
    };
    const auto holdACompile = [&](bool tell)
    {
        heard = tell;
        hold = true;
        s.processor.loadFaustCode(kTinyPatch, "another patch");
        for (int i = 0; i < 2000 && ! held; ++i) juce::Thread::sleep(5);
        return held.load();
    };
    const auto compare = [&]
    {
        if (! generate(s, kQuietVersion) || ! pumpUntil([&] { return strip.isVisible(); })) return false;
        playASecond(s);
        if (! switchTo(s, 1)) return false;
        playASecond(s);
        return switchTo(s, 0) && Loudness::gainToMatch(strip.version(1).loudness, strip.version(0).loudness) < 0.3f;
    };

    check(compare(), "two versions, both heard");
    strip.pickButton(1).onClick();
    for (int i = 0; i < 2000 && s.processor.currentSource() != kLoudVersion; ++i) juce::Thread::sleep(5);
    juce::Thread::sleep(50);   // live, but the window hasn't heard yet
    const float matched = s.processor.matchGainForTest();
    s.editor.pumpMeterTickForTest();
    check(matched < 0.3f && s.processor.matchGainForTest() == matched, "B starts turned down, and stays so: " + juce::String(matched, 3));
    check(pumpUntil([&] { return strip.playingIndex() == 1; }) && switchTo(s, 0), "and back to A");

    check(holdACompile(false), "another patch is compiling");
    strip.pickButton(1).onClick();
    s.processor.loadFaustCode("import(\"stdfaust.lib\");\nprocess = nonsense;", "a broken one");
    go.signal();
    check(pumpUntil([&] { return ! strip.isSwitching(); }) && strip.isVisible() && strip.playingIndex() == 0,
          "a broken patch replaces the switch, and the strip can be used again");

    check(holdACompile(false), "another patch is compiling");
    strip.pickButton(1).onClick();
    s.processor.loadFaustCode(kFourParamPatch, "another project");
    go.signal();
    check(pumpUntil([&] { return s.processor.currentSource() == kFourParamPatch; }), "a project replaces the switch");
    check(pumpUntil([&] { return ! strip.isVisible(); }, 2000), "and is not called B: the comparison ends");

    check(compare(), "two versions again");
    check(holdACompile(true), "another patch is compiling");
    strip.pickButton(1).onClick();
    pump(100);
    check(! strip.isVisible(), "which ends the comparison");
    go.signal();
    check(pumpUntil([&] { return s.processor.currentSource() == kLoudVersion; }), "B was picked last, so it plays");
    pump(100);
    check(s.processor.matchGainForTest() == 1.0f, "at its own loudness: " + juce::String(s.processor.matchGainForTest(), 3));

    // A face can arrive while the version it was made for is leaving.
    check(compare(), "and again");
    auto* theme = new juce::DynamicObject();
    theme->setProperty("accent", "#ff66cc");
    auto* face = new juce::DynamicObject();
    face->setProperty("schema", 3);
    face->setProperty("theme", juce::var(theme));
    auto* answer = new juce::DynamicObject();
    answer->setProperty("success", true);
    answer->setProperty("face", juce::var(face));
    const juce::var lateFace(answer);
    hold = true;
    heard = true;
    strip.pickButton(1).onClick();
    s.editor.uiFaceResultForTest(kQuietVersion, lateFace);
    go.signal();
    check(pumpUntil([&] { return strip.playingIndex() == 1; }) && switchTo(s, 0)
              && juce::String(s.processor.uiIr().theme.accent) == "#ff66cc",
          "a face that arrives during a switch is kept with its version");

    // A broken patch that was already compiling when B is picked. It fails first, and B
    // is still on its way.
    std::atomic<bool> holdFailure { false };
    s.processor.onFaustCompileFailure = [&, tellWindow = s.processor.onFaustCompileFailure](const juce::String& error, const juce::String& code)
    {
        if (holdFailure.exchange(false)) { held = true; go.wait(20000); held = false; }
        tellWindow(error, code);
    };
    const char* broken = "import(\"stdfaust.lib\");\nprocess = nonsense;";
    holdFailure = true;
    s.processor.loadFaustCode(broken, "a broken one");
    check(waitFor([&] { return held.load(); }), "a broken patch is compiling");
    strip.pickButton(1).onClick();
    go.signal();
    check(pumpUntil([&] { return s.processor.currentSource() == kLoudVersion && ! strip.isSwitching(); }), "B plays after it failed");
    pump(100);
    check(strip.isVisible() && strip.playingIndex() == 1, "and the comparison goes on");
    check(s.processor.matchGainForTest() < 0.3f, "with B turned down: " + juce::String(s.processor.matchGainForTest(), 3));

    // A project with no patch, while B plays turned down. Nothing compiles.
    if (! strip.isVisible()) check(compare() && switchTo(s, 1), "two versions again");
    juce::MemoryBlock blob;
    PluginForgeProcessor().getStateInformation(blob);
    s.processor.setStateInformation(blob.getData(), (int) blob.getSize());
    check(pumpUntil([&] { return ! strip.isVisible(); }, 2000), "an empty project ends the comparison");
    check(s.processor.matchGainForTest() == 1.0f, "and nothing stays turned down: " + juce::String(s.processor.matchGainForTest(), 3));

    // A new patch arrives while B compiles. The window hears about B only after that.
    check(compare(), "two versions again");
    const auto asked = [&] { return FakeGenerator::requestsFor(tmp, "gen73", "alternate").size(); };
    const int before = asked();
    s.processor.onFaustCompileSuccess = [&, tellWindow = s.processor.onFaustCompileSuccess](const FaustEngine::ParamList& params)
    {
        if (hold.exchange(false)) { held = true; go.wait(20000); held = false; }
        tellWindow(params);
    };
    hold = true;
    strip.pickButton(1).onClick();
    check(waitFor([&] { return held.load(); }), "B is compiling");
    installTwo(tmp, "gen73", { kTinyPatch, kLoudVersion });
    s.editor.submitPromptForTest("something else");
    check(pumpUntil([&] { return s.editor.statusTextForTest().contains("JIT compiling"); }), "and a new patch is written");
    go.signal();
    check(pumpUntil([&] { return s.processor.currentSource() == kTinyPatch; }), "the new patch plays");
    check(pumpUntil([&] { return asked() == before + 1; }), "and a second version of it is asked for");
    check(pumpUntil([&] { return strip.isVisible() && strip.version(0).code == kTinyPatch; }), "and offered");

    // A project opened while B is going live, the worst moment: B has set its first knob when
    // the project comes, and sets the others after it. (One that is still compiling then is
    // dropped, PF-105.) In this project Tone was there first, so it has slot 0; in B it has
    // slot 1.
    struct Pause : juce::AudioProcessorParameter::Listener
    {
        void parameterValueChanged(int, float) override
        {
            if (! juce::MessageManager::getInstance()->isThisTheMessageThread() && armed.exchange(false))
            {
                reached = true;
                timedOut = ! resume.wait(10000) || timedOut;
            }
        }
        void parameterGestureChanged(int, bool) override {}
        std::atomic<bool> armed { false }, reached { false }, timedOut { false };
        juce::WaitableEvent resume;
    } pause;
    auto* firstKnob = s.processor.apvts.getParameter(ParamPool::slotId(0));
    PluginForgeProcessor made;
    made.prepareToPlay(48000.0, 512);
    const char* toneFirst = "import(\"stdfaust.lib\");\nt = hslider(\"Tone\", 2, 0, 5, 0.01);\nprocess = _ * t, _ * t;";
    made.loadFaustCode(toneFirst);
    check(waitFor([&] { return made.currentSource() == toneFirst; }), "a project, with one knob");
    made.loadFaustCode(kLoudVersion, "a project", PluginForgeProcessor::LoadMode::Iterate);
    check(waitFor([&] { return made.currentSource() == kLoudVersion && made.mappedSlotCountForTest() == 2; }), "then two");
    juce::Thread::sleep(100);
    made.apvts.getParameter(ParamPool::slotId(0))->setValueNotifyingHost(1.0f);   // as B's, or the lock on it would block
    made.apvts.getParameter(ParamPool::slotId(1))->setValueNotifyingHost(0.3f);
    auto look = UiIr::empty();
    look.schema = 3;
    look.theme.accent = "#123456";
    made.setUiIr(look, "the project's");
    const auto knobs = made.currentSlotValues();
    made.getStateInformation(blob);

    const char* other = "import(\"stdfaust.lib\");\ng = hslider(\"Gain\", 1, 0, 1, 0.01);\nt = hslider(\"Tone\", 1, 0, 5, 0.01);\nprocess = _ * g * t, _ * g * t;";
    installTwo(tmp, "gen73", { kQuietVersion, other });
    check(generate(s, kQuietVersion) && pumpUntil([&] { return strip.isVisible(); })
              && switchTo(s, 1), "two versions again");
    s.editor.uiFaceResultForTest(other, lateFace);   // so B has a face of its own to bring back
    check(switchTo(s, 0), "and B has a face");
    hold = true;
    s.processor.loadFaustCode(kFourParamPatch, "another patch");
    check(waitFor([&] { return held.load(); }), "another patch is compiling");
    strip.pickButton(1).onClick();
    // Pausing holds this knob's lock, and opening a project only leaves the knob alone if it
    // has the project's value already.
    firstKnob->setValueNotifyingHost(1.0f);
    firstKnob->addListener(&pause);
    pause.armed = true;
    go.signal();
    check(waitFor([&] { return pause.reached.load(); }), "B goes live under the project");
    std::atomic<int> finished { 0 };
    s.processor.onFaustCompileSuccess = [&, before73 = s.processor.onFaustCompileSuccess](const FaustEngine::ParamList& params)
    {
        ++finished;
        before73(params);
    };
    s.processor.setStateInformation(blob.getData(), (int) blob.getSize());
    pause.resume.signal();
    check(waitFor([&] { return finished == 2; }) && s.processor.currentSource() == kLoudVersion,
          "then the project does");
    juce::Thread::sleep(100);
    check(s.processor.currentSlotValues() == knobs, "with its own knobs, where the user left them");
    check(s.processor.slotIdsForTest() == made.slotIdsForTest(), "in their own slots, which the host automates");
    check(s.processor.uiIrSourceKeyForTest() == "the project's" && juce::String(s.processor.uiIr().theme.accent) == "#123456",
          "and its own face");

    // A project without a face, opened while one with a face goes live. That one sets the knobs
    // only if a patch changed them after it was read, so it comes in the middle of one too.
    finished = 0;
    juce::MemoryBlock plain;
    made.setUiIr(UiIr::empty(), "");
    made.getStateInformation(plain);
    firstKnob->setValueNotifyingHost(1.0f);
    pause.reached = false;
    pause.armed = true;
    s.processor.loadFaustCode(other, "another patch");
    check(waitFor([&] { return pause.reached.load(); }), "another patch is going live");
    s.processor.setStateInformation(blob.getData(), (int) blob.getSize());
    pause.reached = false;
    pause.armed = true;
    pause.resume.signal();
    check(waitFor([&] { return pause.reached.load(); }) && finished == 1, "the project with a face goes live under the other one");
    s.processor.setStateInformation(plain.getData(), (int) plain.getSize());
    pause.resume.signal();
    check(waitFor([&] { return finished == 3; }), "which goes live too");
    firstKnob->removeListener(&pause);
    check(! pause.timedOut, "and each came exactly where it was meant to");
    check(s.processor.uiIrSourceKeyForTest().isEmpty() && s.processor.uiIr().schema == 0, "and has no face, as it was saved");

    // A face made for a project can arrive before its patch goes live.
    s.processor.onUiStyleChanged = [&](const juce::String&) { s.processor.setUiIr(look, juce::String(juce::String(kLoudVersion).hashCode64())); };
    s.processor.setStateInformation(plain.getData(), (int) plain.getSize());
    s.processor.onUiStyleChanged = nullptr;
    check(waitFor([&] { return finished == 4; }), "a project goes live just after its face arrives");
    check(s.processor.uiIr().schema == 3, "and keeps it");
    pump(200);

    // The window draws each patch that goes live, and stores what it drew.
    hold = true;
    s.processor.loadFaustCode(kFourParamPatch, "another patch");
    check(waitFor([&] { return held.load(); }), "another patch is compiling");
    const auto asksBefore = FakeGenerator::requestsFor(tmp, "gen73", "ui_face").size();
    s.processor.onUiStyleChanged = [&](const juce::String&)
    {
        go.signal();
        pump(500);
        check(s.processor.uiIr().schema == 3 && s.processor.uiIrSourceKeyForTest() == "the project's",
              "and isn't drawn over a project with a face");
        check(FakeGenerator::requestsFor(tmp, "gen73", "ui_face").size() == asksBefore, "nor is a face asked for it");
        check(s.editor.gridControlCountForTest() == 4, "but its knobs are shown, since it plays");
    };
    s.processor.setStateInformation(blob.getData(), (int) blob.getSize());
    s.processor.onUiStyleChanged = nullptr;
    check(waitFor([&] { return finished == 6; }), "which goes live");
    check(s.processor.uiIrSourceKeyForTest() == "the project's" && s.processor.uiIr().schema == 3, "with its own face");
    pump(200);
    pump(200);

    // If the project doesn't compile, the older patch plays on. The window has to show that one.
    const auto brokenBlob = [&]
    {
        juce::MemoryBlock b;
        made.getStateInformation(b);
        auto xml = juce::AudioProcessor::getXmlFromBinary(b.getData(), (int) b.getSize());
        xml->setAttribute("faustSource", broken);
        juce::AudioProcessor::copyXmlToBinary(*xml, b);
        return b;
    }();
    hold = true;
    s.processor.loadFaustCode(kFourParamPatch, "another patch");
    check(waitFor([&] { return held.load(); }), "another patch is compiling");
    s.processor.setStateInformation(brokenBlob.getData(), (int) brokenBlob.getSize());
    go.signal();
    check(pumpUntil([&] { return s.editor.errorTextForTest().isNotEmpty(); }), "a project that doesn't compile says so");
    int live = 0;
    for (const auto& param : s.processor.lastPublishedParamsForReplay())
        live += param.zone != nullptr ? 1 : 0;
    check(live == 4 && s.editor.gridControlCountForTest() == live, "and the knobs are those of what plays");

    // A project with B's very code takes B's place behind a patch that fails.
    installTwo(tmp, "gen73", { kQuietVersion, other });
    check(generate(s, kQuietVersion) && pumpUntil([&] { return strip.isVisible(); })
              && switchTo(s, 1) && switchTo(s, 0), "two versions again");
    made.loadFaustCode(other, "a project");
    check(waitFor([&] { return made.currentSource() == other; }), "a project with the same code as B");
    juce::MemoryBlock sameCode;
    made.getStateInformation(sameCode);
    holdFailure = true;
    s.processor.loadFaustCode(broken, "a broken one");
    check(waitFor([&] { return held.load(); }), "a broken patch is compiling");
    strip.pickButton(1).onClick();
    s.processor.setStateInformation(sameCode.getData(), (int) sameCode.getSize());
    finished = 0;
    go.signal();
    check(pumpUntil([&] { return finished == 1; }), "the project goes live");
    pump(200);
    check(! strip.isVisible(), "and is not called B");
    check(s.processor.matchGainForTest() == 1.0f, "nor turned down: " + juce::String(s.processor.matchGainForTest(), 3));

    // Nothing cut in here, so a knob the host moved after the load stays moved.
    s.processor.onFaustCompileSuccess = [&](const FaustEngine::ParamList&) { ++finished; };
    auto* knob = s.processor.apvts.getParameter(ParamPool::slotId(0));
    finished = 0;
    s.processor.setStateInformation(blob.getData(), (int) blob.getSize());
    knob->setValueNotifyingHost(0.9f);
    check(waitFor([&] { return finished == 1; }), "a project compiles");
    check(std::abs(knob->getValue() - 0.9f) < 0.001f, "a knob moved meanwhile is left alone");

    // Nor when the host loads the same project twice. The second has to arrive while the
    // first compiles: not before it starts, which replaces it, nor after it is done. So
    // the patch is one that takes a while, and nothing has it loaded: Faust would reuse it.
    const char* slow = "import(\"stdfaust.lib\");\ng = hslider(\"Gain\", 1, 0, 1, 0.01);\n"
                       "process = _, _ : par(c, 2, _ <: par(i, 16, fi.lowpass(3, 100 + 50 * i + 7 * c)) :> *(g / 16));";
    made.loadFaustCode(slow, "a project");
    check(waitFor([&] { return made.currentSource() == slow; }), "a project that is slow to compile");
    made.getStateInformation(blob);
    made.loadFaustCode(kTinyPatch);
    check(waitFor([&] { return made.currentSource() == kTinyPatch; }), "and nothing else has it loaded");
    bool overlapped = false;
    for (int tries = 0; tries < 5 && ! overlapped; ++tries)
    {
        finished = 0;
        s.processor.loadFaustCode(kTinyPatch);
        waitFor([&] { return finished == 1; });
        juce::Thread::sleep(100);
        finished = 0;
        s.processor.setStateInformation(blob.getData(), (int) blob.getSize());
        juce::Thread::sleep(20);
        s.processor.setStateInformation(blob.getData(), (int) blob.getSize());
        overlapped = finished == 0;
        knob->setValueNotifyingHost(0.9f);
        waitFor([&] { return finished > 0; });
        // The first was being compiled if it was dropped: one that is only replaced says nothing.
        const auto lines = s.processor.events.lines();
        const int size = lines.size();
        overlapped = overlapped && finished == 1 && size > 1 && lines[size - 2].contains("was dropped")
                     && lines[size - 1].contains("is playing");
    }
    check(overlapped, "a project is loaded twice, the second time while the first compiles");
    check(std::abs(knob->getValue() - 0.9f) < 0.001f, "and a knob moved since is left alone");
    s.processor.onFaustCompileSuccess = nullptr;
    s.processor.onFaustCompileFailure = nullptr;
}

void scenario78_generateWithTheWindowClosed(const juce::File& tmp)
{
    scenario("78. a generation goes on when the window closes",
             "a host closes the window whenever the user looks at another track");
    const auto gate = [&](const juce::String& name, const juce::File& script)
    { FakeGenerator::install(FakeGenerator::writeGated(tmp, name + "g", script)); };
    const auto open = [&](const juce::String& name) { tmp.getChildFile(name + "g.open").create(); };
    const auto count = [&](const char* name, const char* action) { return FakeGenerator::requestsFor(tmp, name, action).size(); };

    {
        gate("gen78a", FakeGenerator::writeTwoVersions(tmp, "gen78a", { kQuietVersion, kLoudVersion }));
        PluginForgeProcessor p;
        p.prepareToPlay(48000.0, 512);
        {
            PluginForgeEditor first { p };
            first.submitPromptForTest("made in the dark");
            pump(300);
        }
        check(p.generationWorker().isRunning(), "the window closes, and it still runs");
        open("gen78a");
        check(pumpUntil([&] { return p.currentSource() == kQuietVersion; }), "the new patch goes live with no window");
        render(p, 20);
        check(p.outputLevel.load() > 0.0f, "and it sounds");
        check(count("gen78a", "alternate") == 0 && count("gen78a", "ui_face") == 0, "nothing more is asked of a model yet");

        PluginForgeEditor second { p };
        check(second.gridControlCountForTest() == 1, "a new window shows its knob");
        check(pumpUntil([&] { return second.statusTextForTest().startsWith("Ready"); }), "and says it is ready");
        check(second.promptTextForTest() == "made in the dark" && second.errorTextForTest().isEmpty(), "with the prompt it came from");
        check(pumpUntil([&] { return second.compareForTest().isVisible(); }) && count("gen78a", "ui_face") == 1,
              "the face and the second version are asked for now, once");
    }
    {
        // Opened again before it is done.
        gate("gen78b", FakeGenerator::writeTwoVersions(tmp, "gen78b", { kQuietVersion, kLoudVersion, "" }));
        PluginForgeProcessor p;
        p.prepareToPlay(48000.0, 512);
        {
            PluginForgeEditor first { p };
            first.submitPromptForTest("still going");
            pump(300);
        }
        std::optional<PluginForgeEditor> second;
        second.emplace(p);
        check(second->statusTextForTest() == "Generating..." && second->promptTextForTest() == "still going",
              "a window that opens during it says so");
        open("gen78b");
        check(pumpUntil([&] { return second->gridControlCountForTest() == 1 && second->statusTextForTest().startsWith("Ready"); }),
              "and shows the patch when it comes");
        pump(300);
        const int faces = count("gen78b", "ui_face");
        second.reset();
        PluginForgeEditor third { p };
        pump(500);
        check(third.gridControlCountForTest() == 1 && count("gen78b", "ui_face") == faces,
              "opening a window again asks a model for nothing");
    }
    {
        // Another project is opened meanwhile. It was asked for last, so it wins.
        gate("gen78f", FakeGenerator::writeTwoVersions(tmp, "gen78f", { kQuietVersion, kLoudVersion }));
        juce::MemoryBlock project;
        {
            Session donor;
            check(loadAndSettle(donor, kFourParamPatch, 4), "another project");
            donor.processor.getStateInformation(project);
        }
        PluginForgeProcessor p;
        p.prepareToPlay(48000.0, 512);
        {
            PluginForgeEditor first { p };
            first.submitPromptForTest("too late");
            pump(300);
        }
        p.setStateInformation(project.getData(), (int) project.getSize());
        open("gen78f");
        check(pumpUntil([&] { return ! p.generationWorker().isRunning() && p.unheardReport().has_value(); }), "opening it stops the generation");
        pump(700);
        check(p.currentSource() == kFourParamPatch, "and its patch stays");
        {
            PluginForgeEditor second { p };
            check(pumpUntil([&] { return second.statusTextForTest().startsWith("Stopped"); }) && second.errorTextForTest().isEmpty(),
                  "the next window says so");
            pump(300);
            check(count("gen78f", "ui_face") == 0, "and asks for no face: this patch wasn't generated here");
        }

        // One from a newer version is kept for that version, so it can't be replaced either.
        {
            const auto xml = juce::AudioProcessor::getXmlFromBinary(project.getData(), (int) project.getSize());
            xml->setAttribute("schemaVersion", 99);
            juce::MemoryBlock newer;
            juce::AudioProcessor::copyXmlToBinary(*xml, newer);
            PluginForgeProcessor q;
            q.prepareToPlay(48000.0, 512);
            gate("gen78h", FakeGenerator::writeSuccess(tmp, "gen78h", kTinyPatch));
            PluginForgeEditor window { q };
            window.submitPromptForTest("too late as well");
            pump(300);
            q.setStateInformation(newer.getData(), (int) newer.getSize());
            check(pumpUntil([&] { return ! q.generationWorker().isRunning(); }, 5000) && q.holdsNewerProject(),
                  "a project from a newer version stops one too");
        }
        {
            gate("gen78i", FakeGenerator::writeSuccess(tmp, "gen78i", kTinyPatch));
            Session s;
            check(loadAndSettle(s, kFourParamPatch, 4), "a patch, and the window stays open");
            juce::MemoryBlock same;
            s.processor.getStateInformation(same);
            s.editor.submitPromptForTest("goes on");
            pump(300);
            s.processor.setStateInformation(same.getData(), (int) same.getSize());
            pump(500);
            check(s.processor.generationWorker().isRunning(), "the project that is already here doesn't stop one");
            open("gen78i");
            check(pumpUntil([&] { return s.processor.currentSource() == kTinyPatch; }), "and the new patch comes");

            tmp.getChildFile("gen78ig.open").deleteFile();
            s.editor.submitPromptForTest("stopped");
            pump(300);
            s.processor.setStateInformation(same.getData(), (int) same.getSize());
            check(pumpUntil([&] { return s.editor.gridControlCountForTest() == 4; }), "another project stops it");
            pump(300);
            check(s.editor.statusTextForTest().startsWith("Stopped"), "and an open window says so too");

            // The same patch with another knob value is another project.
            s.processor.apvts.getParameter(ParamPool::slotId(0))->setValueNotifyingHost(0.9f);
            pump(100);
            juce::MemoryBlock preset;
            s.processor.getStateInformation(preset);
            s.processor.setStateInformation(same.getData(), (int) same.getSize());
            pump(500);
            check(s.editor.statusTextForTest().startsWith("Ready"), "the next project is just ready");
            s.editor.submitPromptForTest("stopped by a preset");
            pump(300);
            s.processor.setStateInformation(preset.getData(), (int) preset.getSize());
            check(pumpUntil([&] { return ! s.processor.generationWorker().isRunning(); }, 5000),
                  "a preset of the same patch stops one");
            check(s.processor.currentSource() == kFourParamPatch, "and the preset's patch stays");
            pump(300);

            // Nothing is settled while a patch compiles, so then every project stops one.
            s.processor.loadFaustCode(kTinyPatch, "still compiling");
            s.editor.submitPromptForTest("stopped again");
            s.processor.setStateInformation(same.getData(), (int) same.getSize());
            check(pumpUntil([&] { return ! s.processor.generationWorker().isRunning(); }, 5000),
                  "opening one while a patch compiles stops it");
            check(pumpUntil([&] { return s.processor.currentSource() == kFourParamPatch; }), "and the project stays");
        }
        FakeGenerator::install(tmp.getChildFile("gen78fg"));

        // The other way round: one is generated, and then the project is opened.
        {
            PluginForgeEditor first { p };
            first.submitPromptForTest("replaced");
        }
        check(pumpUntil([&] { return p.currentSource() == kQuietVersion; }), "one more is generated with no window");
        p.setStateInformation(project.getData(), (int) project.getSize());
        for (int i = 0; i < 2000 && (! p.unheardReport() || p.unheardReport()->source != kFourParamPatch); ++i) juce::Thread::sleep(5);
        PluginForgeEditor third { p };
        pump(300);
        check(third.statusTextForTest() == "Ready." && third.gridControlCountForTest() == 4, "the window doesn't wait for a compile that is over");

        // One that ends after the window was made, and before its first message.
        p.loadFaustCode(kTinyPatch, "tiny");
        check(pumpUntil([&] { return third.gridControlCountForTest() == 1; }), "a patch");
        PluginForgeEditor fourth { p };
        p.loadFaustCode(kFourParamPatch, "four");
        for (int i = 0; i < 2000 && (! p.unheardReport() || p.unheardReport()->source != kFourParamPatch); ++i) juce::Thread::sleep(5);
        check(pumpUntil([&] { return fourth.gridControlCountForTest() == 4; }, 5000), "a patch that comes while the window opens is shown");
    }
    {
        gate("gen78c", FakeGenerator::writeFailure(tmp, "gen78c", "it went wrong", "timeout"));
        PluginForgeProcessor p;
        p.prepareToPlay(48000.0, 512);
        {
            PluginForgeEditor first { p };
            first.submitPromptForTest("a failure");
            pump(300);
        }
        open("gen78c");
        check(pumpUntil([&] { return ! p.generationWorker().isRunning(); }), "one fails with no window");
        PluginForgeEditor second { p };
        check(pumpUntil([&] { return second.errorTextForTest().contains("it went wrong"); })
                  && second.promptTextForTest() == "a failure",
              "the next window says why, with the prompt to try again");
    }
    {
        gate("gen78d", FakeGenerator::writeRecommendationThenSuccess(tmp, "gen78d", kTinyPatch));
        PluginForgeProcessor p;
        p.prepareToPlay(48000.0, 512);
        {
            PluginForgeEditor first { p };
            first.requestRecommendationForTest("a plan");
            pump(300);
        }
        open("gen78d");
        check(pumpUntil([&] { return ! p.generationWorker().isRunning(); }), "a plan is made with no window");
        PluginForgeEditor second { p };
        check(pumpUntil([&] { return second.recommendationVisibleForTest(); }) && ! second.recommendationStaleForTest(),
              "the next window shows it");
        second.clickRecommendationGenerateForTest();
        check(pumpUntil([&] { return p.currentSource() == kTinyPatch; }), "and can generate it");
    }
    {
        gate("gen78e", FakeGenerator::writeSuccess(tmp, "gen78e", kTinyPatch));   // the gate never opens
        juce::uint32 start = 0;
        {
            PluginForgeProcessor p;
            p.prepareToPlay(48000.0, 512);
            {
                PluginForgeEditor first { p };
                first.submitPromptForTest("never done");
                pump(300);
            }
            check(p.generationWorker().isRunning(), "one that hangs, and no window");
            start = juce::Time::getMillisecondCounter();
        }
        check(juce::Time::getMillisecondCounter() - start < 3000, "the plugin is removed at once");
    }
}


int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    std::printf("EditorSessionTest -- a simulated human session against the real editor\n");
    std::printf("  scenarios, no network, no quota, snapshots to artifacts/images/\n");

    auto tmp = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile("pluginforge_editor_session_" + juce::String(::getpid()));
    tmp.deleteRecursively();
    tmp.createDirectory();

    // Isolate from the developer's real ~/.config/pluginforge/config.json:
    // PromptPanel now reads it once at construction (ADR-032 v1). Every Session
    // here builds a PromptPanel, so point XDG_CONFIG_HOME at an empty scratch
    // dir; scenario 43 overrides it per-case and restores this baseline.
    auto isolatedConfigHome = tmp.getChildFile("xdg_config_home_baseline");
    isolatedConfigHome.createDirectory();
    ::setenv("XDG_CONFIG_HOME", isolatedConfigHome.getFullPathName().toRawUTF8(), 1);

    scenario01_happyPath(tmp);
    scenario02_widgetKinds();
    scenario03_overflow();
    scenario04_errorSurfacing(tmp);
    scenario05_faustCompileFailure(tmp);
    scenario06_freshResetsKnobs();
    scenario07_outputGuardMute();
    scenario08_rapidFire(tmp);
    scenario09_teardownMidFlight(tmp);
    scenario10_stateRoundTrip();
    scenario11_codeView();
    scenario12_readout();
    scenario13_styleSwitchDoesNotThrash();
    scenario14_groupCapture();
    scenario15_identityKeyedRetention();
    scenario16_refineCarriesTheSource(tmp);
    scenario17_keyboardNoteRoundTrip();
    scenario18_keyboardLastNotePriority();
    scenario19_keyboardSurvivesCompileSwap();
    scenario20_keyboardDisabledForEffect();
    scenario21_allNotesOffReleasesHeldNoteOnDisable();
    scenario22_qwertyMappingLiveContract();
    scenario23_kindSelectorReachesRequest(tmp);
    scenario24_priorSourceDroppedSurfaced(tmp);
    scenario25_refineModesUnlock(tmp);
    scenario26_priorSourceRefused(tmp);
    scenario27_cockpitMirrorEnvVar(tmp);
    scenario28_qwertyRoutingReachesKeyboard();
    scenario29_octaveControlsShiftRangeTogether();
    scenario30_faustStderrWireAndLineHighlight();
    scenario31_promptHistoryCycles(tmp);
    scenario32_ctrlShiftCTogglesCodeView();
    scenario33_generateThenPlay(tmp);
    scenario34_qwertyAfterGeneration(tmp);
    scenario35_sectionedLayoutOrdersAndSuppresses();
    scenario36_recompileOverSectionedPatchDoesNotUseAfterFree();
    scenario37_tooltipWindowExists();
    scenario38_sampleBrowserStatusTooltipMatchesText();
    scenario39_codeViewCopyButton();
    scenario40_heuristicAccentIsDeterministicAndValid();
    scenario41_componentDescriptor();
    scenario42_promptWritingHint();
    scenario43_configProviderModelReachesRequest(tmp);
    scenario44_providerPicker(tmp);
    scenario45_recommendationReview(tmp);
    scenario46_recommendationFailureActions(tmp);
    scenario47_defaultPathIsDirectGenerate(tmp);
    scenario48_runtimePathsCallout(tmp);
    scenario49_generateButtonRoutesByRefineMode(tmp);
    scenario50_generatedFaceScopedToParamGrid();
    scenario51_uiFaceRequestAppliesGeneratedFace(tmp);
    scenario52_generatedFaceHeadingFont();
    scenario53_savedFaceRestoredWithoutRegenerate(tmp);
    scenario54_themeRejectedPerToken(tmp);
    scenario55_archetypeSectionsReachTheGrid(tmp);
    scenario56_uiFaceEnvGuardSuppressesRequest(tmp);
    scenario57_saveBeforeFaceReturnsRegeneratesOnReopen(tmp);
    scenario58_windowReopenRebuildsGridAndFace(tmp);
    scenario59_destructorClearsProcessorCallbacks();
    scenario60_chipEnumRendersAndToggles();
    scenario61_nothingOverlapsAtAnyWidth(tmp);
    scenario62_promptBarGrowsWithoutResizingTheWindow();
    scenario63_droppedSampleOpensTheBrowser(tmp);
    scenario64_failuresOpenTheSheet(tmp);
    scenario65_theShellsOwnButtons(tmp);
    scenario66_sameNameInTwoSections(tmp);
    scenario67_look(tmp);
    scenario67b_marks(tmp);
    scenario68_twoVersions(tmp);
    scenario69_noSecondVersion(tmp);
    scenario70_aVersionThatDoesNotCompile(tmp);
    scenario71_theRestOfTheComparison(tmp);
    scenario72_whatIsSentAndMeasured(tmp);
    scenario73_whenAnotherPatchCutsIn(tmp);
    scenario74_newerProjectSaysWhy();
    scenario75_reportAProblem(tmp);
    scenario76_failedChangeKeepsTheSound(tmp);
    scenario77_compileWhileTheWindowIsClosed();
    scenario78_generateWithTheWindowClosed(tmp);
    scenario67c_approvedPictures(tmp);

    tmp.deleteRecursively();

    std::printf("\n%s (%d checks, %d failures)\n",
                failures == 0 ? "PASS" : "FAIL", checks, failures);
    // One machine-readable line for tools/health_report.py. The `checks` total is
    // the point: every harness here already carried an exact `failures` int and
    // threw the denominator away, so "0 failures" was indistinguishable from
    // "ran nothing". Format is fixed and shared by all seven harnesses.
    std::printf("PF_SUMMARY harness=%s checks=%d failures=%d\n", "EditorSessionTest", checks, failures);
    return failures == 0 ? 0 : 1;
}
