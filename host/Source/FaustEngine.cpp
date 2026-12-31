#include "FaustEngine.h"
#include "ParamIdentity.h"
#include "VoiceContract.generated.h"
// ParamPool::POOL_SIZE is the one number the macro-slot check below needs.
// FaustEngine has otherwise never depended on ParamPool (the dependency runs
// the other way: ParamPool.h includes FaustEngine.h for ParamList), so this
// is a new edge, not a cycle -- reading it here is preferred over a second
// hand-copied "64" in this file, which is exactly the kind of drift-prone
// duplication CLAUDE.md's Faust-vs-JSON-IR reasoning and the voice-label
// contract (FaustEngine.cpp:239-260 vs llm/prompts/instrument_prompt.txt)
// both warn against.
#include "ParamPool.h"
#include <cmath>
#include <sstream>
#include <thread>
#include <faust/dsp/llvm-dsp.h>
#include <faust/gui/UI.h>

// ---------------------------------------------------------------------------
// ParamCapture — minimal UI that records slider metadata during buildUserInterface.
// MapUI stores zone pointers but discards init/min/max/step; this captures all four.
// ---------------------------------------------------------------------------
struct ParamCapture : public UI
{
    FaustEngine::ParamList params;

    // ── Group nesting state ─────────────────────────────────────────────────
    // Every open*Box pushes, every closeBox pops, so the stack is exactly the
    // chain of groups enclosing whatever widget arrives next. openedBoxes counts
    // pushes so the OUTERMOST box (Faust's filename wrapper) can be identified
    // by position rather than by name -- a patch is free to contain a real group
    // whose name matches the file, and dropping that one by name would be wrong.
    std::vector<std::string> groupStack;
    int openedBoxes = 0;
    int closedBoxes = 0;

    // ADR-029 §2: parallel to groupStack, pushed/popped in lockstep, so the
    // innermost real group's orientation survives to consume() the same way
    // currentGroup() survives the name. orientationStack[0] is always the
    // outermost filename wrapper's orientation and is skipped the same way
    // currentGroup() skips groupStack[0].
    std::vector<FaustEngine::GroupOrientation> orientationStack;

    void pushGroup(const char* label, FaustEngine::GroupOrientation orientation)
    {
        groupStack.emplace_back(label ? label : "");
        orientationStack.push_back(orientation);
        ++openedBoxes;
    }

    FaustEngine::GroupOrientation currentOrientation() const
    {
        return orientationStack.size() > 1   // > 1: at least one real group beyond
                                             // the wrapper, mirrors currentGroup()'s
                                             // "i = 1 skips the wrapper" loop bound
                   ? orientationStack.back()
                   : FaustEngine::GroupOrientation::None;
    }

    // Slash-joined, outermost first, with Faust's filename wrapper dropped.
    // Empty for a parameter declared outside any group -- the fallback case a
    // sectioned layout has to handle.
    std::string currentGroup() const
    {
        std::string out;
        for (size_t i = 1; i < groupStack.size(); ++i)   // i = 1 skips the wrapper
        {
            if (groupStack[i].empty())
                continue;                                // unnamed box adds no level
            if (! out.empty())
                out += '/';
            out += groupStack[i];
        }
        return out;
    }

    // ── Pending declare() metadata ──────────────────────────────────────────
    // Faust emits metadata as declare(zone, key, value) calls immediately
    // BEFORE the widget they describe, all carrying that widget's zone pointer:
    //
    //     declare(&fHslider0, "scale", "log");
    //     declare(&fHslider0, "unit",  "Hz");
    //     addHorizontalSlider("Cutoff", &fHslider0, 1e3, 2e1, 2e4, 1.0);
    //
    // (Verified against `faust -lang cpp` output, 2026-07-21.) Note the label
    // reaching addHorizontalSlider is "Cutoff" -- the bracketed metadata is
    // already stripped, so it CANNOT be recovered by parsing the label. This
    // accumulator is the only way to see it. Mirrors APIUI's fCurrentScale
    // approach, including resetting after each widget consumes it.
    FAUSTFLOAT*         pendingZone  = nullptr;
    FaustEngine::Scale  pendingScale = FaustEngine::Scale::None;
    std::string         pendingUnit;
    bool                pendingIsMenu = false;
    std::string         pendingStyle;   // ADR-029 §2: raw [style:...] value, verbatim

    void declare(FAUSTFLOAT* zone, const char* key, const char* value) override
    {
        // A declare for a different zone means the previous widget never
        // arrived (bargraph, or a form we ignore); drop the stale accumulation
        // rather than letting it leak onto the next widget.
        if (zone != pendingZone)
        {
            pendingZone   = zone;
            pendingScale  = FaustEngine::Scale::None;
            pendingUnit.clear();
            pendingIsMenu = false;
            pendingStyle.clear();
        }

        const std::string k = key ? key : "";
        const std::string v = value ? value : "";

        if (k == "scale")
        {
            if (v == "log")      pendingScale = FaustEngine::Scale::Log;
            else if (v == "exp") pendingScale = FaustEngine::Scale::Exp;
        }
        else if (k == "unit")
        {
            pendingUnit = v;
        }
        else if (k == "style")
        {
            // "menu{'A':0;'B':1}" / "radio{...}" -- both are discrete choosers.
            pendingIsMenu = v.rfind("menu", 0) == 0 || v.rfind("radio", 0) == 0;
            pendingStyle  = v;   // kept verbatim -- "knob" previously had nowhere to go
        }
    }

    // Attaches whatever declare() accumulated for this zone, then clears it so
    // the next widget starts clean.
    FaustEngine::ParamInfo consume(const char* label, FAUSTFLOAT* zone,
                                   float init, float fmin, float fmax, float step,
                                   FaustEngine::Kind kind)
    {
        FaustEngine::ParamInfo info { label ? label : "", init, fmin, fmax, step, kind };
        info.zone        = zone;
        info.group       = currentGroup();
        info.orientation = currentOrientation();

        // Stable identity, derived here and nowhere else. Collisions are resolved
        // against the ids assigned EARLIER IN THIS SAME PASS, which is why the
        // scan is over `params` rather than over some external registry: two
        // controls can only collide within one patch.
        {
            std::vector<std::string> taken;
            taken.reserve(params.size());
            for (const auto& p : params)
                taken.push_back(p.id);

            info.id = ParamIdentity::disambiguate(
                          ParamIdentity::base(info.group, info.label), taken);
        }

        if (zone != nullptr && zone == pendingZone)
        {
            info.scale  = pendingScale;
            info.unit   = pendingUnit;
            info.isMenu = pendingIsMenu;
            info.style  = pendingStyle;
        }

        pendingZone   = nullptr;
        pendingScale  = FaustEngine::Scale::None;
        pendingUnit.clear();
        pendingIsMenu = false;
        pendingStyle.clear();
        return info;
    }

    void addHorizontalSlider(const char* label, FAUSTFLOAT* zone, FAUSTFLOAT init,
                              FAUSTFLOAT fmin, FAUSTFLOAT fmax, FAUSTFLOAT step) override
    {
        params.push_back(consume(label, zone, float(init), float(fmin), float(fmax),
                                 float(step), FaustEngine::Kind::HSlider));
    }
    void addVerticalSlider(const char* label, FAUSTFLOAT* zone, FAUSTFLOAT init,
                            FAUSTFLOAT fmin, FAUSTFLOAT fmax, FAUSTFLOAT step) override
    {
        params.push_back(consume(label, zone, float(init), float(fmin), float(fmax),
                                 float(step), FaustEngine::Kind::VSlider));
    }
    void addNumEntry(const char* label, FAUSTFLOAT* zone, FAUSTFLOAT init,
                     FAUSTFLOAT fmin, FAUSTFLOAT fmax, FAUSTFLOAT step) override
    {
        params.push_back(consume(label, zone, float(init), float(fmin), float(fmax),
                                 float(step), FaustEngine::Kind::NumEntry));
    }
    void addButton(const char* label, FAUSTFLOAT* zone) override
    {
        params.push_back(consume(label, zone, 0.0f, 0.0f, 1.0f, 1.0f,
                                 FaustEngine::Kind::Button));
    }
    void addCheckButton(const char* label, FAUSTFLOAT* zone) override
    {
        params.push_back(consume(label, zone, 0.0f, 0.0f, 1.0f, 1.0f,
                                 FaustEngine::Kind::CheckButton));
    }
    // ── Bargraphs — outputs, captured since 2026-08-02 ──────────────────────
    // These were empty bodies, so `hbargraph`/`vbargraph` were invisible to the
    // entire host: a patch could publish a level meter and nothing downstream
    // ever learned it existed. The information was always delivered here, on the
    // same UI interface as the sliders; it was simply dropped -- the same shape as
    // the group-nesting callbacks below, which were empty until 2026-07-31.
    //
    // A bargraph has min/max but NO init and NO step. Verified in the installed
    // header, not recalled: /usr/include/faust/gui/UI.h:66-67 declares
    //     addHorizontalBargraph(const char* label, REAL* zone, REAL min, REAL max)
    // against :60-61
    //     addHorizontalSlider(label, REAL* zone, REAL init, REAL min, REAL max, REAL step)
    // -- two fewer arguments, and the two that are missing are exactly the ones a
    // control the user turns would need. So the default is
    // synthesised as the minimum -- a meter at rest reads its floor, which is what
    // a silent signal measures -- and the step as 0, meaning continuous. Neither
    // is a value the patch author supplied, and neither is used to drive audio:
    // ParamMap only reads them for DISPLAY on a control that is never written.
    void addHorizontalBargraph(const char* label, FAUSTFLOAT* zone,
                               FAUSTFLOAT fmin, FAUSTFLOAT fmax) override
    {
        params.push_back(consume(label, zone, float(fmin), float(fmin), float(fmax),
                                 0.0f, FaustEngine::Kind::Meter));
    }
    void addVerticalBargraph(const char* label, FAUSTFLOAT* zone,
                             FAUSTFLOAT fmin, FAUSTFLOAT fmax) override
    {
        params.push_back(consume(label, zone, float(fmin), float(fmin), float(fmax),
                                 0.0f, FaustEngine::Kind::Meter));
    }
    void addSoundfile(const char*, const char*, Soundfile**) override {}

    // ── Group nesting ───────────────────────────────────────────────────────
    // These four were empty bodies until 2026-07-31, so every parameter arrived
    // as a flat list and a sectioned layout was impossible. The information was
    // always here -- Faust interleaves these calls with the widget adds -- it was
    // simply dropped. See ParamInfo::group for the verified call sequence.
    //
    // The outermost box is skipped: Faust wraps the entire UI in one box named
    // after the .dsp file, which is a filename, not a section. Tracking depth
    // rather than testing the name keeps that robust when a patch happens to
    // name a real group the same thing as the file.
    void openTabBox(const char* label) override
    {
        pushGroup(label, FaustEngine::GroupOrientation::Tab);
    }
    void openHorizontalBox(const char* label) override
    {
        pushGroup(label, FaustEngine::GroupOrientation::Horizontal);
    }
    void openVerticalBox(const char* label) override
    {
        pushGroup(label, FaustEngine::GroupOrientation::Vertical);
    }

    void closeBox() override
    {
        // Defensive: a malformed UI tree could close more boxes than it opened.
        // Faust does not do this, but ParamCapture must not corrupt memory if a
        // future libfaust ever did.
        if (! groupStack.empty())
            groupStack.pop_back();
        if (! orientationStack.empty())
            orientationStack.pop_back();
        ++closedBoxes;
    }
};

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Voice-control extraction.
//
// Mirrors dsp_voice::extractPaths (/usr/include/faust/dsp/poly-dsp.h:233-254),
// which matches on the SUFFIX of a control's full path: endsWith(path,"/gate"),
// "/freq", "/key", "/gain", "/vel", "/velocity". ParamInfo::label is exactly
// that last path component (ParamCapture records the widget label Faust hands
// it, with the group path kept separately), so comparing the whole label is the
// same test.
//
// Exact and case-sensitive, matching Faust. See the VoiceControls comment in
// FaustEngine.h for why leniency here would be a trap rather than a kindness.
//
// The match tables (kGateLabels/kFreqLabels/kGainLabels) are GENERATED from
// llm/voice_contract.json by tools/gen_voice_contract.py -- the same file
// llm/prompts/instrument_prompt.txt's GENERATED VOICE CONTRACT block comes
// from, so the two cannot say different things. See VoiceContract.generated.h.
// ---------------------------------------------------------------------------
namespace
{
FaustEngine::VoiceControls extractVoiceControls(const FaustEngine::ParamList& params)
{
    FaustEngine::VoiceControls vc;

    for (const auto& p : params)
    {
        if (p.zone == nullptr)
            continue;

        // First match wins per role, across params AND across a zone's own
        // label list (checked in the generated table's order, which is the
        // canonical match order). Faust collects EVERY matching path into a
        // vector and drives them all; a patch with two "gate" controls is
        // pathological, and taking the first keeps this phase simple. Phase 1
        // hands the job to dsp_poly, which does the vector properly.
        //
        // A param's label can equal at most ONE of the six accepted strings,
        // so checking the three zones independently (rather than the original
        // if/else-if chain across all six) cannot double-assign a param --
        // there is no string that appears in two of the tables below.
        if (! vc.gate)
            for (const auto& e : pf::VoiceContract::kGateLabels)
                if (p.label == e.name) { vc.gate = p.zone; break; }

        if (! vc.freq)
            for (const auto& e : pf::VoiceContract::kFreqLabels)
                if (p.label == e.name) { vc.freq = p.zone; vc.freqIsKey = e.rawUnits; break; }

        if (! vc.gain)
            for (const auto& e : pf::VoiceContract::kGainLabels)
                if (p.label == e.name) { vc.gain = p.zone; vc.gainIsVel = e.rawUnits; break; }
    }

    return vc;
}

// The parameters the USER controls: everything except the three the voice owns.
//
// This matters for correctness, not tidiness. ParamPool::pushToFaust writes
// every mapped slot into its zone on EVERY block. If "gate" stayed mapped, that
// write would land after noteOn's and clamp the gate to whatever the slider
// says -- so a note would either never start or never stop, depending on the
// slider. Same for freq: the pitch would be the knob's, not the note's.
//
// Filtered by ZONE IDENTITY against what extractVoiceControls actually bound,
// not by re-testing the six names. Two reasons, and the second is a real defect
// the name-list version had:
//   - the two functions cannot disagree, because there is only one decision;
//   - extractVoiceControls binds FIRST MATCH PER ROLE, so a patch declaring both
//     "freq" and "key" drives only one of them. Excluding by name withheld BOTH,
//     leaving the unbound one invisible AND unwritten -- a control the user could
//     not reach and nothing else moved. It now stays an ordinary knob.
//
// Only applied when the patch is a full instrument, so an effect that happens to
// have a slider named "freq" (a sine oscillator, say) is untouched.
FaustEngine::ParamList withoutVoiceControls(const FaustEngine::ParamList& params,
                                            const FaustEngine::VoiceControls& vc)
{
    FaustEngine::ParamList out;
    out.reserve(params.size());

    for (const auto& p : params)
    {
        if (p.zone == vc.gate || p.zone == vc.freq || p.zone == vc.gain)
            continue;

        out.push_back(p);
    }

    return out;
}

// ---------------------------------------------------------------------------
// Post-compile validation gate (Brief F).
//
// Faust will happily compile a `process` that cannot actually run in this
// host: too many channels, an instrument that declares only PART of the
// voice contract, more controls than the macro pool holds. None of that is a
// Faust error -- the DSP is built and buildUserInterface() succeeds -- so
// nothing before this point ever notices. This is what notices, and it runs
// from runCompile() BEFORE Step 1 of the atomic swap (see below): a fatal
// finding aborts the compile and the previously-live DSP, if any, is left
// running untouched, exactly as an existing compile error already does.
//
// Deliberately static and deterministic: every input is either the compiled
// dsp's own getNumInputs()/getNumOutputs() or the ParamList/VoiceControls
// already computed a few lines above in runCompile. No LLM call, no
// correction, no regeneration -- this reports, it does not fix.
//
// ⚠️ WHAT THIS GATE DOES NOT, AND CANNOT, CATCH: whether the topology is what
// the PROMPT asked for. bench/ladder_corpus.json entry 1 ("a mono-to-stereo
// duplicator") compiles to 2 inputs -> 1 output -- the reverse of the
// request, but 2 in / 1 out is individually a perfectly legal stereo-in
// patch, indistinguishable here from one that meant to do exactly that. No
// static check on the compiled DSP alone can tell those apart; it needs the
// PROMPT's intended topology captured as a separate acceptance assertion and
// compared after compile, which is a different mechanism and a separate
// brief (see spec-evidence/structure-gaps.md §4 and OPEN_QUESTIONS.md Q1,
// and docs/decisions.md's PluginSpec ADR). Do not try to close that gap here.
// ---------------------------------------------------------------------------
struct GateFinding
{
    std::string check;      // stable identifier, for tests and logs
    std::string expected;
    std::string found;
    bool        fatal;      // false => warning: logged, does not block the swap
};

// Every check reads only the compiled dsp's channel counts and the ParamList/
// VoiceControls runCompile already has in hand -- nothing here re-derives
// anything, in the same spirit as withoutVoiceControls() above being keyed on
// ZONE IDENTITY rather than re-testing the six label spellings.
std::vector<GateFinding> validatePatch(int numIns, int numOuts,
                                       const FaustEngine::VoiceControls& vc,
                                       const FaustEngine::ParamList& publishedParams)
{
    std::vector<GateFinding> findings;
    const int maxCh = FaustEngine::kMaxChannels;

    // The output bus is fixed stereo (FaustEngine.h's kMaxChannels comment);
    // routing more than that would index past JUCE's channel array. See the
    // primary sources this replaces cited in the old arity-gate comment this
    // check absorbs: juce_AudioSampleBuffer.h:342,441 and faust/dsp/dsp.h:192.
    if (numOuts > maxCh)
        findings.push_back({ "output-channels",
                             "at most " + std::to_string(maxCh)
                                 + " outputs -- this plugin is stereo; write "
                                   "`process = <left>, <right>;` for stereo or "
                                   "a single expression for mono",
                             std::to_string(numOuts) + " outputs", true });

    if (numIns > maxCh)
        findings.push_back({ "input-channels",
                             "at most " + std::to_string(maxCh) + " inputs",
                             std::to_string(numIns) + " inputs", true });

    // A process with no output at all has nothing for the host to play.
    // Checked, verified UNREACHABLE through the real compiler today: every
    // zero-output source tried (`process = 0 : !;`, `par(i,0,_)`, `0,0:!,!`)
    // is refused by createDSPFactoryFromString itself ("the Faust program has
    // no output signal") -- so `f` is null and `dsp` never exists (see the
    // `if (!f)` bail-out above) before this gate ever runs. Kept anyway, same
    // reasoning as the `dsp == nullptr` branch in process() above (PF-023):
    // cheap insurance against that compiler guarantee ever loosening, not a
    // condition observed to fire.
    if (numOuts < 1)
        findings.push_back({ "zero-outputs", ">= 1 output",
                             std::to_string(numOuts) + " outputs", true });

    // A patch that matches exactly TWO of gate/freq|key/gain|vel|velocity
    // (the exact match list at FaustEngine.cpp:252-257, read here via `vc`
    // rather than re-tested) is not classified as an instrument by
    // VoiceControls::valid() -- so today it silently becomes an ordinary
    // effect with two knobs confusingly named e.g. "gate" and "freq" that
    // MIDI never drives. That is precisely the "compiles cleanly and is
    // silently dead" failure the brief exists to catch.
    //
    // Threshold is TWO, deliberately not "one or more". Measured against
    // host/tests/OfflineRenderTest.cpp's own corpus (kInstruments, "sine with
    // a freq knob"): a lone "freq" slider on an ordinary effect is an
    // EXISTING, DELIBERATE, documented case ("an ordinary effect with a
    // 'freq' slider and no gate is NOT an instrument... This is the case
    // that makes the detection safe for the existing corpus") -- and "gate"
    // and "gain" are themselves common effect-parameter names in their own
    // right (a noise gate's threshold; any effect's output gain), so a single
    // match is weak evidence of instrument INTENT. Two independent labels
    // matching at once is a materially stronger signal that a voice contract
    // was attempted and something was renamed out from under it, which the
    // corpus contains no counter-example for (every entry is 0-of-3 or 3-of-3).
    const int voiceLabelCount = (vc.gate  != nullptr ? 1 : 0)
                              + (vc.freq  != nullptr ? 1 : 0)
                              + (vc.gain  != nullptr ? 1 : 0);
    if (voiceLabelCount == 2)
    {
        std::string missing;
        if (vc.gate == nullptr) missing += "gate ";
        if (vc.freq == nullptr) missing += "freq/key ";
        if (vc.gain == nullptr) missing += "gain/vel/velocity ";
        findings.push_back({ "instrument-voice-contract",
                             "all three of gate, freq|key, gain|vel|velocity, or at most one of them",
                             "missing " + missing + "-- declares two of three voice-contract roles",
                             true });
    }

    // publishedParams already excludes the voice controls (withheld above)
    // and, for an ordinary effect, includes only what buildUserInterface
    // reported -- so filtering by isWritable here mirrors exactly what
    // ParamPool::remap's own `eligible` pass counts against the 64-slot
    // budget (ParamPool.cpp), rather than re-deriving a second rule for it.
    int writableCount = 0;
    for (const auto& p : publishedParams)
        if (FaustEngine::isWritable(p.kind))
            ++writableCount;

    // NOT fatal, despite the brief's literal ask -- deliberately overridden
    // against existing, tested, documented product behaviour (PF-051,
    // PluginProcessor.cpp's loadFaustCode): a patch with more controls than
    // the pool holds ALREADY compiles and runs today, with the first 64
    // mapped and the surplus logged as unreachable
    // (`remapResult.overflowed`) rather than refused outright -- "the DSP is
    // live and correct, and 64 of its controls do work, so refusing the
    // patch outright would be a worse answer than a partial one the user is
    // told about." host/tests/EditorSessionTest.cpp pins this with a real
    // 70-param patch ("compiled and settled at the pool ceiling"). Making
    // this fatal would silently reverse that decision rather than extend it,
    // which is a product call this brief did not make -- flagged in
    // OPEN_QUESTIONS.md rather than decided here.
    if (writableCount > ParamPool::POOL_SIZE)
        findings.push_back({ "param-count",
                             "at most " + std::to_string(ParamPool::POOL_SIZE) + " controls",
                             std::to_string(writableCount) + " controls", false });

    // Not fatal: an effect that happens to need no audio input (a pure
    // generator) or an instrument that also reads one (say, a vocoder voice)
    // both compile and run fine -- this is a "does this look right" nudge,
    // not a rule broken. See VoiceControls::valid() for what "instrument"
    // means here.
    const bool isInstrument = vc.valid();
    if (! isInstrument && numIns == 0)
        findings.push_back({ "channel-role-mismatch",
                             "an effect normally reads at least one audio input",
                             "0 inputs", false });
    else if (isInstrument && numIns != 0)
        findings.push_back({ "channel-role-mismatch",
                             "an instrument normally takes no audio input",
                             std::to_string(numIns) + " inputs", false });

    return findings;
}
} // namespace

void FaustEngine::noteOn(int note, int velocity)
{
    FAUSTFLOAT* freq = voiceFreq.load(std::memory_order_relaxed);
    FAUSTFLOAT* gain = voiceGain.load(std::memory_order_relaxed);
    FAUSTFLOAT* gate = voiceGate.load(std::memory_order_relaxed);

    if (freq == nullptr || gain == nullptr || gate == nullptr)
        return;

    // Same conversions Faust applies (poly-dsp.h:163-166, :240-251): "/freq"
    // wants Hz via the equal-tempered formula, "/key" the raw note number;
    // "/gain" wants velocity normalised to 0-1, "/vel" the raw 0-127.
    *freq = voiceFreqIsKey.load(std::memory_order_relaxed)
                ? static_cast<FAUSTFLOAT>(note)
                : static_cast<FAUSTFLOAT>(440.0 * std::pow(2.0, (note - 69) / 12.0));

    *gain = voiceGainIsVel.load(std::memory_order_relaxed)
                ? static_cast<FAUSTFLOAT>(velocity)
                : static_cast<FAUSTFLOAT>(velocity / 127.0);

    // Gate LAST. The envelope triggers on this edge, and it must not fire until
    // the pitch and level it should sound at are already in place -- otherwise
    // the attack is a sample or more of the PREVIOUS note.
    *gate = static_cast<FAUSTFLOAT>(1);

    currentNote = note;
    noteStart.restart = noteStart.heard;
    noteStart.isNew   = true;
    noteStart.release = false;
}

void FaustEngine::noteOff(int note)
{
    FAUSTFLOAT* gate = voiceGate.load(std::memory_order_relaxed);
    if (gate == nullptr)
        return;

    // Last-note-priority: release only if this is the note that is actually
    // sounding. Without the check, releasing a note the player already replaced
    // by a newer one would cut the newer note short -- the classic monosynth
    // legato bug, and very audible when trills overlap by a few samples.
    if (note != currentNote)
        return;

    // A note that begins and ends within one block still gets that block.
    if (noteStart.isNew)
        noteStart.release = true;
    else
        *gate = static_cast<FAUSTFLOAT>(0);
    currentNote = -1;
}

void FaustEngine::allNotesOff()
{
    if (FAUSTFLOAT* gate = voiceGate.load(std::memory_order_relaxed))
        *gate = static_cast<FAUSTFLOAT>(0);

    currentNote = -1;
}

void FaustEngine::clearTails()
{
    if (auto* dsp = activeDSP.load(std::memory_order_acquire))
    {
        dsp->instanceConstants(dsp->getSampleRate());
        dsp->instanceClear();
    }
    noteStart = {};     // the last sample played is a tail too
}

void FaustEngine::silenceVoice()
{
    silenceAsked.store(true, std::memory_order_release);
}

void FaustEngine::silenceIfAsked()
{
    if (silenceAsked.exchange(false, std::memory_order_acq_rel))
        allNotesOff();
}

FaustEngine::FaustEngine()
{
    // libfaust keeps its compiler state in globals, so two compiles in one process
    // corrupt each other. This turns on libfaust's own process-wide lock, which then
    // covers factory creation, instance creation and both deletions
    // (faust/dsp/llvm-dsp.h, startMTDSPFactories). It has to be libfaust's rather
    // than ours: the Fx and Synth plugins are separate binaries sharing one
    // libfaust.so. Never paired with stopMTDSPFactories, which would remove the lock
    // from under every other instance.
    //
    // Here, not at the first compile: the call is an unsynchronised "create it if
    // null", and a function-local static guards it only within one binary. Two
    // workers in two binaries could each create a lock and then overlap. Construction
    // normally happens on the host's main thread, one instance at a time, but nothing
    // here enforces that.
    static const bool libfaustLocked = startMTDSPFactories();
    jassertquiet(libfaustLocked);
}

FaustEngine::~FaustEngine()
{
    // Backstop only — PluginForgeProcessor's destructor calls shutdown() first,
    // while the objects the compile callback touches are still alive. See the
    // warning on shutdown() in FaustEngine.h.
    shutdown();

    delete activeDSP.load();
    if (factory)
        deleteDSPFactory(factory);
}

void FaustEngine::shutdown()
{
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        if (stopping)
            return;                 // idempotent
        stopping = true;
        hasJob   = false;           // drop anything queued but not started
        pendingCb = nullptr;
    }
    jobCv.notify_all();
    compiler.cancel();              // or the join below waits for a compile that may never end

    if (worker.joinable())
        worker.join();
}

void FaustEngine::prepare(double sampleRate, int blockSize)
{
    const bool rateChanged = (sampleRate != sr);

    // Output staging for arity mismatches, sized HERE because process() is the
    // audio thread and setSize allocates. Deliberately above the !rateChanged
    // early return: a host may change the block size while keeping the sample
    // rate (device buffer-size change is the common case), and a scratch buffer
    // sized for the old block would be overrun by the new one.
    //
    // Not guarded by the drain below: JUCE contracts prepareToPlay and
    // processBlock as non-concurrent.
    scratch.setSize(kMaxChannels, blockSize, /*keepExistingContent*/ false,
                    /*clearExtraSpace*/ true, /*avoidReallocating*/ false);

    // PF-018. Storing the members was ALL this used to do. If the host changed
    // sample rate after a patch went live, the DSP kept running at the rate it was
    // instanceInit'd with — every rate-dependent constant wrong, so a 1 kHz filter
    // sat at 2 kHz and a 500 ms delay ran 250 ms, silently, until the next
    // recompile. Hosts do this routinely: switching audio device, changing project
    // rate, or offline bounce at a different rate.
    if (! rateChanged)
        return;

    // Same drain protocol as compile() steps 1-2, and for the same reason: the
    // audio thread may be inside process() right now, and instanceConstants
    // rewrites the very state compute() is reading.
    //
    // compileMutex is taken FIRST so this cannot interleave with a compile's own
    // swap. Neither is ever held on the audio thread, so this cannot block it —
    // the audio thread only ever touches the ready/audioBusy atomics.
    //
    // SUBTLE: `sr` and activeDSP are both read under the lock, with no early exit for
    // "nothing is live yet". A first compile may already have called init(sr) and not
    // published its DSP: it would go live at the old rate, and nobody would correct it.
    std::lock_guard<std::mutex> lock(compileMutex);
    sr = sampleRate;

    // Nothing live to re-init. A later compile() will init at the new rate.
    llvm_dsp* dsp = activeDSP.load(std::memory_order_acquire);
    if (dsp == nullptr)
        return;

    // Step 1: no NEW audio-thread section may start. seq_cst for the same
    // store->load handshake reason spelled out in compile().
    ready.store(false, std::memory_order_seq_cst);

    // Step 2: drain in-flight sections. Bounded by one audio callback.
    while (audioBusy.load(std::memory_order_seq_cst) != 0)
        std::this_thread::yield();

    // Step 3: re-init. instanceConstants + instanceClear is the documented pair
    // for a rate change that KEEPS control values (faust/dsp/dsp.h:135-143 —
    // instanceConstants "init instance constant state"; instanceClear "init
    // instance state (like delay lines...) but keep the control parameter
    // values"). Deliberately NOT instanceInit(), which also calls
    // instanceResetUserInterface() and would throw away the user's knob positions
    // on a device switch. Delay lines must be cleared: their contents are samples
    // at the OLD rate, and reading them at the new one is a burst of garbage.
    dsp->instanceConstants(static_cast<int>(sr));
    dsp->instanceClear();

    // Step 4: republish. `ready` was true before Step 1: only a swap and this function
    // lower it, both under compileMutex, and both raise it again.
    ready.store(true, std::memory_order_release);
}

int FaustEngine::liveDspSampleRateForTest() const
{
    llvm_dsp* dsp = activeDSP.load(std::memory_order_acquire);
    return dsp != nullptr ? dsp->getSampleRate() : 0;
}

void FaustEngine::setParamValue(const std::string& label, float value)
{
    activeUI.setParamValue(label, value);
}

void FaustEngine::process(juce::AudioBuffer<float>& buffer)
{
    // SUBTLE: don't look at `ready` again here. Only enterAudio() decides whether a block
    // plays. A swap lowers `ready` while this block is running and then waits for it, so
    // a second look would skip compute() halfway through: an effect would let one dry block
    // through, and an instrument would play whatever the host left in the buffer.
    //
    // relaxed is safe: enterAudio()'s load of ready already synchronised all writes
    // the compile thread made before setting ready=true (including the new DSP pointer).
    llvm_dsp* dsp = activeDSP.load(std::memory_order_relaxed);

    // PF-023, defense in depth. The invariant (ready==true => activeDSP!=null) does
    // hold in the current swap protocol, so this branch is unreachable today —
    // which is exactly why it is cheap. Without it there is ZERO margin if the
    // ordering in compile() is ever changed, and the failure mode is a segfault on
    // the audio thread: the worst place in the program to take one. A null DSP
    // means passthrough.
    if (dsp == nullptr)
        return;

    const int n        = buffer.getNumSamples();
    const int bufChans = buffer.getNumChannels();

    // relaxed for the same reason as activeDSP above: the acquire on `ready`
    // already published these together with the DSP they describe (Step 3b).
    const int numIns  = dspNumIns.load(std::memory_order_relaxed);
    const int numOuts = dspNumOuts.load(std::memory_order_relaxed);

    if (n == 0)
        return;     // nothing to play, and a waiting note must not be used up

    // Stack arrays, not vectors: this is the audio thread and kMaxChannels is a
    // compile-time bound.
    float* const* bufChannels = buffer.getArrayOfWritePointers();
    float* ins [kMaxChannels] = { nullptr, nullptr };
    float* outs[kMaxChannels] = { nullptr, nullptr };

    // The overwhelmingly common case, every stereo effect: the patch's arity matches the
    // host's exactly. In place, no copy.
    const bool inPlace = numIns == bufChans && numOuts == bufChans;

    // ── Mismatched arity ────────────────────────────────────────────────────
    // The compile-time gate in runCompile guarantees numIns <= kMaxChannels and
    // 1 <= numOuts <= kMaxChannels, so the only cases reaching here are a patch
    // with fewer channels than the host: mono in, mono out, or a split.
    //
    // Compute into `scratch` rather than in place. Faust's compute() is only
    // safe with inputs == outputs when the arities agree; with 1-in/2-out,
    // output 0 would share storage with input 0 and the second output would read
    // an input the first had already overwritten.
    //
    // Defensive: a block larger than prepare() was told about would overrun the
    // staging buffer. Passing the dry signal through is the safe failure — and
    // it is silent, which is why prepare() sizes from the host's own blockSize
    // rather than a guess.
    if (! inPlace && (scratch.getNumSamples() < n || scratch.getNumChannels() < numOuts))
        return;

    for (int ch = 0; ch < numIns; ++ch)
        ins[ch] = bufChannels[ch < bufChans ? ch : bufChans - 1];
    for (int ch = 0; ch < numOuts; ++ch)
        outs[ch] = inPlace ? bufChannels[ch] : scratch.getWritePointer(ch);

    // ── Notes ───────────────────────────────────────────────────────────────
    FAUSTFLOAT* gate = voiceGate.load(std::memory_order_relaxed);
    auto& note = noteStart;
    const bool up = gate != nullptr && *gate != static_cast<FAUSTFLOAT>(0);
    int from = 0;

    if (up && note.restart)
    {
        // One sample with the gate down is enough for the envelope to start again. A patch
        // without an envelope goes silent for that sample, so it isn't played. The last one is
        // repeated here, and the join below improves on that.
        *gate = static_cast<FAUSTFLOAT>(0);
        dsp->compute(1, ins, outs);
        *gate = static_cast<FAUSTFLOAT>(1);
        for (int ch = 0; ch < numOuts; ++ch)
            if (std::isfinite(note.last[ch]))
                outs[ch][0] = note.last[ch];
        from = 1;
        note.joining = true;
    }
    note.restart = false;

    // In a block of one sample there is nothing left: the note itself comes with the next.
    if (from < n)
    {
        float* in [kMaxChannels] = { nullptr, nullptr };
        float* out[kMaxChannels] = { nullptr, nullptr };
        for (int ch = 0; ch < numIns; ++ch)
            in[ch] = ins[ch] + from;
        for (int ch = 0; ch < numOuts; ++ch)
            out[ch] = outs[ch] + from;
        dsp->compute(n - from, in, out);

        const int rest = n - from;
        for (int ch = 0; gate != nullptr && ch < numOuts; ++ch)
        {
            // Faust's envelopes start again from zero, whatever was still sounding, and that is a
            // click. The jump fades out instead, in about 10 ms at 48 kHz. But not every envelope
            // starts from zero, and noise, a high note or the edge of a square moves a long way by
            // itself. Adding that back would be a thump. So the jump has to stand out from the steps
            // of the last 20 ms or so, long enough to have seen the wave's own edges, and from the
            // first few of the new note. (It spans two steps, because of the sample with the gate down.)
            if (note.joining)
            {
                float usual = note.step[ch];
                for (int i = 1; i < juce::jmin(rest, 8); ++i)
                    usual = juce::jmax(usual, std::abs(out[ch][i] - out[ch][i - 1]));
                const float jump = note.last[ch] - out[ch][0];
                note.fade[ch] = std::isfinite(jump) && std::abs(jump) > 3.0f * usual ? jump : 0.0f;
                if (from == 1 && std::isfinite(jump))
                    outs[ch][0] = 0.5f * (note.last[ch] + out[ch][0] + note.fade[ch]);
            }
            if (note.fade[ch] != 0.0f)
            {
                for (int i = 0; i < rest; ++i)
                {
                    out[ch][i] += note.fade[ch];
                    note.fade[ch] *= 0.99f;
                }
                if (std::abs(note.fade[ch]) < 1.0e-5f)
                    note.fade[ch] = 0.0f;
            }
            for (int i = 0; i < rest; ++i)
            {
                note.step[ch] = juce::jmax(0.999f * note.step[ch], std::abs(out[ch][i] - note.last[ch]));
                note.last[ch] = out[ch][i];
            }
        }

        note.joining = note.isNew = false;
        if (note.release && gate != nullptr)
            *gate = static_cast<FAUSTFLOAT>(0);
        note.release = false;
    }
    note.heard = up && from < n;

    if (inPlace)
        return;

    // Fan the patch's outputs back across the host's channels. A mono patch
    // (numOuts == 1) is DUPLICATED to both, which is the whole point: before
    // this, channel 1 kept the untouched dry input, so a generated sine came out
    // of the left speaker with the dry signal still on the right.
    for (int ch = 0; ch < bufChans; ++ch)
        juce::FloatVectorOperations::copy(bufChannels[ch],
                                          outs[ch < numOuts ? ch : numOuts - 1],
                                          n);
}

void FaustEngine::compile(const juce::String& faustCode, CompileCallback cb, std::function<bool()> stillWanted)
{
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        if (stopping)
            return;                 // shutting down: drop the request

        // Single slot: a newer request replaces an older un-started one. Rapid
        // Generate clicks should land on the last prompt, not work through a
        // backlog of prompts the user has already abandoned.
        pendingCode = faustCode.toStdString();
        pendingCb   = std::move(cb);
        pendingWanted = std::move(stillWanted);
        hasJob      = true;

        if (!worker.joinable())     // started lazily, on first use
            worker = std::thread([this] { workerLoop(); });
    }
    jobCv.notify_one();
}

void FaustEngine::workerLoop()
{
    for (;;)
    {
        std::string     code;
        CompileCallback cb;
        std::function<bool()> stillWanted;
        {
            std::unique_lock<std::mutex> lock(jobMutex);
            jobCv.wait(lock, [this] { return hasJob || stopping; });
            if (stopping)
                return;
            code   = std::move(pendingCode);
            cb     = std::move(pendingCb);
            stillWanted = std::move(pendingWanted);
            hasJob = false;
        }

        runCompile(code, cb, stillWanted);
    }
}

void FaustEngine::runCompile(const std::string& code, const CompileCallback& cb,
                             const std::function<bool()>& stillWanted)
{
    // Not under compileMutex: prepare() takes it on the host's thread, and must not wait for
    // a compile.
    std::string errorMsg;
    llvm_dsp_factory* f = compiler.compile(code, errorMsg);

    {
        // Per instance: orders this swap against prepare(). Never held on the
        // audio thread.
        std::lock_guard<std::mutex> lock(compileMutex);

        if (!f)
        {
            if (! compiler.wasCancelled())   // shutting down: nobody to tell
                cb({}, errorMsg);
            return;
        }

        llvm_dsp* dsp = f->createDSPInstance();
        if (!dsp)
        {
            deleteDSPFactory(f);
            cb({}, "createDSPInstance() returned null");
            return;
        }

        dsp->init(static_cast<int>(sr));

        // Read topology LIVE off the compiled instance -- never a declared or
        // cached source. dsp->getNumInputs()/getNumOutputs() are libfaust's own
        // accessors (faust/dsp/dsp.h), the same ones process()'s arity routing
        // reads at runtime via dspNumIns/dspNumOuts below.
        const int numIns  = dsp->getNumInputs();
        const int numOuts = dsp->getNumOutputs();

        // Bail out before publishing if shutdown began while libfaust was working.
        // Past this point the protocol calls cb(), which reaches into ParamPool and
        // the processor's handlers — the very objects a teardown is dismantling.
        // Discarding a compile nobody will hear is free; calling back into a
        // half-destroyed processor is not.
        {
            std::lock_guard<std::mutex> lock(jobMutex);
            if (stopping)
            {
                delete dsp;
                deleteDSPFactory(f);
                return;
            }
        }

        // Capture parameter metadata (min/max/default/step) for the ParamPool.
        ParamCapture capture;
        dsp->buildUserInterface(&capture);

        // Does this patch declare the voice contract? Decided here, once, from
        // the compiled DSP itself -- no metadata, no prompt cooperation, nothing
        // for the model to forget. See VoiceControls in FaustEngine.h.
        const VoiceControls vc = extractVoiceControls(capture.params);

        // What ParamPool and the editor see. For an instrument the three voice
        // controls are withheld: they belong to note events, not to knobs, and
        // leaving them mapped would let pushToFaust overwrite every note.
        const ParamList publishedParams =
            vc.valid() ? withoutVoiceControls(capture.params, vc) : capture.params;

        // ── Post-compile validation gate ────────────────────────────────────
        // Runs HERE: after the DSP and its parameters are known, but before
        // Step 1 of the swap below begins, so a fatal finding can refuse the
        // swap outright and leave whatever was previously live untouched. See
        // the big comment on validatePatch() above for what this deliberately
        // does and does not catch.
        const auto gateFindings = validatePatch(numIns, numOuts, vc, publishedParams);

        bool gateFatal = false;
        std::string gateMessage = "This patch fails the post-compile validation gate:";
        for (const auto& finding : gateFindings)
        {
            if (! finding.fatal)
                continue;
            gateFatal = true;
            gateMessage += "\n  - " + finding.check + ": expected " + finding.expected
                         + "; found " + finding.found + ".";
        }

        if (gateFatal)
        {
            delete dsp;
            deleteDSPFactory(f);
            cb({}, gateMessage);
            return;
        }

        // Warnings do not block the swap -- logged the same way PF-051's
        // slot-overflow condition is (PluginProcessor.cpp's loadFaustCode),
        // which is the existing precedent for "the patch is fine, but odd".
        for (const auto& finding : gateFindings)
            if (! finding.fatal)
                juce::Logger::writeToLog(
                    "PluginForge: validation gate warning [" + juce::String(finding.check)
                    + "] expected " + juce::String(finding.expected)
                    + "; found " + juce::String(finding.found));

        if (stillWanted && ! stillWanted())
        {
            delete dsp;
            deleteDSPFactory(f);
            return;
        }

        // Build the MapUI for audio-thread parameter writes.
        // SUBTLE: newUI holds raw float* pointers into dsp's internal memory.
        // It becomes invalid the moment dsp is deleted — they are always swapped together.
        MapUI newUI;
        dsp->buildUserInterface(&newUI);

        // ── Atomic swap ──────────────────────────────────────────────────────────
        // Protocol rationale (both bugs this replaced): docs/fixplan_pushtofaust_swap.md.
        //
        // Step 1: signal not-ready so no NEW audio-thread section starts.
        // SUBTLE: seq_cst, not release — this store must be globally ordered before
        // the audioBusy load in Step 2 (store→load handshake with enterAudio(); a
        // release store can reorder past that load and both threads see stale values).
        ready.store(false, std::memory_order_seq_cst);

        // Step 2: drain in-flight audio-thread sections. processBlock() brackets all
        // engine use in enterAudio()/exitAudio(); once audioBusy hits zero, no reader
        // holds activeDSP or activeUI. Spinning is fine here: this is the compile
        // worker (never the audio thread) and the wait is bounded by one audio
        // callback.
        while (audioBusy.load(std::memory_order_seq_cst) != 0)
            std::this_thread::yield();

        // Step 3: swap the DSP pointer. acq_rel acquires the old value (deleted in
        // Step 7) and releases the new value to the audio thread.
        llvm_dsp* old = activeDSP.exchange(dsp, std::memory_order_acq_rel);

        // Step 3a: publish the voice contract WITH the DSP it describes. Same
        // ordering argument as the arity below: written here, while ready is
        // false and no audio-thread section is in flight, and made visible by
        // Step 6's release store.
        //
        // Cleared first so a patch that is NOT an instrument cannot inherit the
        // previous patch's zones -- which would be a use-after-free, since those
        // point into the DSP deleted in Step 7.
        voiceGate.store(vc.gate, std::memory_order_relaxed);
        voiceFreq.store(vc.freq, std::memory_order_relaxed);
        voiceGain.store(vc.gain, std::memory_order_relaxed);
        voiceFreqIsKey.store(vc.freqIsKey, std::memory_order_relaxed);
        voiceGainIsVel.store(vc.gainIsVel, std::memory_order_relaxed);
        voiceValid.store(vc.valid(), std::memory_order_relaxed);
        currentNote = -1;   // the old note belongs to a DSP that is about to die
        noteStart = {};

        // Step 3b: publish the new DSP's arity WITH it. relaxed is sufficient —
        // these are read on the audio thread only after the acquire on `ready`
        // (Step 6's release store), which orders every write in this block. They
        // must not be written anywhere else: an arity that disagreed with
        // activeDSP would route audio into the wrong channel count.
        dspNumIns.store(numIns, std::memory_order_relaxed);
        dspNumOuts.store(numOuts, std::memory_order_relaxed);

        // Step 4: swap the MapUI. Plain move is safe now — the drain in Step 2
        // proved no audio-thread call is inside setParamValue() on the old one
        // (this closes the TOCTOU reported 2026-07-18).
        activeUI = std::move(newUI);

        // Step 5: swap factory ownership, then publish the new param labels while
        // ready is still false. cb → ParamPool::remap() runs here, on this thread,
        // inside compileMutex — so any block that later observes ready==true sees
        // the new DSP and the new labels together, never the old-labels/new-DSP
        // mismatch that caused the setParamValue-not-found spam.
        llvm_dsp_factory* oldFactory = factory;
        factory = f;
        cb(publishedParams, "");

        // Step 6: mark ready. store-release pairs with the load in enterAudio():
        // all writes above (activeDSP, activeUI, factory, labels) are
        // visible to the audio thread after it observes ready=true.
        ready.store(true, std::memory_order_release);

        // Step 7: free the old objects — off the audio thread (heap deallocation is
        // not RT-safe), and after ready=true so the audio gap excludes the multi-ms
        // LLVM factory teardown. Safe: old/oldFactory became unreachable in Steps
        // 3–5 and the drain guarantees no reader still holds them.
        delete old;
        if (oldFactory)
            deleteDSPFactory(oldFactory);
    }
}

const char* FaustEngine::libraryVersion() { return getCLibFaustVersion(); }
