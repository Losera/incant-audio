// ---------------------------------------------------------------------------
// SwapModelTest -- the patch swap, run in every order rather than one lucky one.
//
// ParamPoolTsanTest and AuditionThreadingTest hammer the swap with real threads. They see
// the orders the machine happens to produce, and a window of a few instructions may never
// be hit. This compiles the REAL FaustEngine.cpp, ParamPool.cpp, OutputGuard.cpp and
// PluginProcessor.cpp against ModelThreads.h in place of std::atomic, std::mutex and
// std::thread, puts a small fake in place of libfaust, and runs each scenario below once per
// order. There is no second description of the protocol that could drift from the code.
//
// WHAT MUST HOLD, in every order
//   1. No DSP, zone or audition buffer is used after it is freed. (The fake DSP's
//      registry says which one; AddressSanitizer backs it up.)
//   2. No two threads are inside one DSP at once, and what one leaves there is ordered
//      before the next one's use (vector clocks, from the memory orders the code asks for).
//   3. Nothing the audio thread reads is replaced while a block is between enterAudio()
//      and exitAudio().
//   4. Whenever `ready` is true, the DSP, its labels, its voice zones and its channel counts
//      belong together.
//   5. A block that got in is played by one patch from start to end: knobs pushed, every
//      sample computed once and in order, notes heard, none left that no key can stop, the
//      output guard run before it leaves. A block that didn't leaves the engine alone.
//   6. Nobody waits for ever, and at the end the newest patch that compiled is live, at the
//      host's rate, with nothing leaked.
//   7. The four operations of each "lower my flag, then look at yours" handshake are
//      seq_cst (ready and audioBusy, auditionActive and audioBusy).
//
// WHAT THIS CAN'T SAY
//   * "Every order" means every one with at most kSwitches forced switches. PF_SWAP_SWITCHES=3
//     goes deeper and takes much longer.
//   * Weak memory: no value is ever stale here. Rule 7 and the clocks of rule 2 are what make
//     that fair, by the C++ memory model. It is an argument, not a run on such a CPU.
//   * A thread is stopped only at a modelled operation, inside a live fake DSP, or before a
//     knob is written. Plain memory is watched only where a rule above names it, and in
//     OutputGuard. A race on FaustEngine::sr shows up only by its result, and one on
//     currentNote not at all.
//   * Only the std types renamed below are modelled. If the swap starts using another one
//     (a fence, a shared_mutex, a JUCE lock), add it to ModelThreads.h.
//   * libfaust, JUCE's own threads and the host are not modelled.
//
// Run: ./SwapModelTest            every scenario, then every fault, in parallel processes
//      ./SwapModelTest <scenario> [fault]      one of them, in this process
// ---------------------------------------------------------------------------
#include "ModelThreads.h"

// Rule 6 counts the engine's own leaks, and the rest at exit are JUCE's. Short malloc stacks
// save a quarter of the time; ASAN_OPTIONS brings them back.
extern "C" const char* __asan_default_options() { return "detect_leaks=0:malloc_context_size=1"; }

// Everything the sources include has to come before the renaming, or it would be renamed too.
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <fstream>
#include <optional>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <faust/gui/MapUI.h>

#define private public            // llvm_dsp's constructor, and the engine's atomics by name
#include <faust/dsp/llvm-dsp.h>

#define atomic             model_atomic
#define mutex              model_mutex
#define condition_variable model_condition_variable
#define thread             model_thread
#define this_thread        model_this_thread

#include "../Source/FaustEngine.h"
#include "../Source/ParamMap.h"

// The one plain write the audio thread makes per knob. Stopping before each one is what lets
// a swap land in the middle of ParamPool::pushToFaust.
void aboutToWriteZone(const FaustEngine::ParamInfo&);
namespace ParamMap
{
inline float mapSlotToZoneWatched(float norm, const FaustEngine::ParamInfo& info)
{
    aboutToWriteZone(info);
    return mapSlotToZone(norm, info);
}
}
#include "../Source/FaustEngine.cpp"
#define mapSlotToZone mapSlotToZoneWatched
#include "../Source/ParamPool.cpp"
#undef mapSlotToZone
#include "../Source/OutputGuard.cpp"
#include "../Source/PluginEditor.h"

// The editor isn't part of this, and PluginProcessor.cpp only needs something to create.
struct NoEditor : juce::AudioProcessorEditor
{
    explicit NoEditor(PluginForgeProcessor& p) : juce::AudioProcessorEditor(p) {}
};
#define PluginForgeEditor NoEditor
#include "../Source/PluginProcessor.cpp"
#undef PluginForgeEditor
GenerationWorker::~GenerationWorker() = default;   // nothing is generated here, so it has no thread to join
void GenerationWorker::projectOpened(int) {}

#undef atomic
#undef mutex
#undef condition_variable
#undef thread
#undef this_thread
#undef private

namespace
{
using model::kAudio;
using model::kMessage;
using model::kWorker;
using model::sched;
using model::Op;

constexpr int    kSwitches = 2;       // per run; see "what this can't say"
constexpr int    kBlock    = 8;
constexpr int    kKey      = 60;      // pressed on the on-screen keyboard
constexpr double kRate     = 44100.0;

[[noreturn]] void violated(const std::string& what) { sched().fail(what); }

// ── The fake libfaust ───────────────────────────────────────────────────────
// Its programs are "<channels in> <channels out> <control>...", or "bad".
struct FakeDsp;
std::vector<FakeDsp*> liveDsps;
int                   liveFactories = 0;

struct FakeFactory : llvm_dsp_factory
{
    std::string code;
    FakeFactory()  { ++liveFactories; }
    ~FakeFactory() override { --liveFactories; }
    llvm_dsp* createDSPInstance() override;
};

struct FakeDsp : llvm_dsp
{
    std::string              code;
    int                      ins = 0, outs = 0, rate = 0;
    std::vector<std::string> controls;
    std::unique_ptr<float[]> zones;
    llvm_dsp_factory*        madeBy = nullptr;
    bool                     published = false;
    bool                     oldRateInside = false;   // delay lines still hold the old rate
    bool                     tail = false;            // or what played before
    int                      inside = -1;       // the thread in a method of this DSP
    model::Touched           last;

    explicit FakeDsp(const std::string& program) : code(program)
    {
        std::istringstream in(program);
        in >> ins >> outs;
        for (std::string c; in >> c;)
            controls.push_back(c);
        zones = std::make_unique<float[]>(controls.size() + 1);
        liveDsps.push_back(this);
    }
    ~FakeDsp() override
    {
        use("delete", [] {});
        liveDsps.erase(std::find(liveDsps.begin(), liveDsps.end(), this));
    }

    // Rule 2. Only this DSP's own state is touched between the two halves, and a thread can
    // be stopped between them, as it can in the middle of a real compute().
    template <typename Fn>
    void use(const char* what, Fn&& fn)
    {
        sched().note(std::string(what) + " \"" + code + "\"");
        if (inside >= 0)
            violated(std::string(what) + " while the " + model::kNames[inside] + " thread is inside the same DSP");
        touch(what);
        inside = sched().current;
        fn();
        if (published)               // before that, no other thread can reach it
            sched().point(nullptr, true);
        inside = -1;
    }
    void touch(const char* what)
    {
        if (! last.orderedBeforeNow())
            violated(std::string(what) + ": the last use of this DSP, by another thread, isn't ordered before it");
        last.now();
    }

    int  getNumInputs() override  { return ins; }
    int  getNumOutputs() override { return outs; }
    int  getSampleRate() override { return rate; }
    void init(int sr) override              { use("init", [&] { rate = sr; }); }
    void instanceConstants(int sr) override { use("instanceConstants", [&] { rate = sr; oldRateInside = true; }); }
    void instanceClear() override           { use("instanceClear", [&] { oldRateInside = tail = false; }); }
    void buildUserInterface(UI* ui) override
    {
        use("buildUserInterface", [&]
        {
            ui->openVerticalBox("dsp");
            for (size_t i = 0; i < controls.size(); ++i)
                if (controls[i] == "gate") ui->addButton("gate", &zones[i]);
                else                       ui->addHorizontalSlider(controls[i].c_str(), &zones[i], 0.5f, 0.0f, 1.0f, 0.01f);
            ui->closeBox();
        });
    }
    void compute(int count, float** in, float** out) override;

    bool instrument() const { return std::count(controls.begin(), controls.end(), "gate") > 0; }
    int  knobs() const      { return (int) controls.size() - (instrument() ? 3 : 0); }
    float zone(const char* n) const { return zones[(size_t) (std::find(controls.begin(), controls.end(), n) - controls.begin())]; }
    bool owns(const float* zone) const { return zone >= zones.get() && zone < zones.get() + controls.size(); }
};

llvm_dsp* FakeFactory::createDSPInstance()
{
    auto* dsp = new FakeDsp(code);
    dsp->madeBy = this;
    return dsp;
}

FakeDsp* ownerOf(const float* zone)
{
    for (auto* d : liveDsps)
        if (d->owns(zone))
            return d;
    return nullptr;
}

// ── What each thread is doing ───────────────────────────────────────────────
struct Section
{
    bool     counted = false;     // audioBusy went up, `ready` not read yet
    bool     in      = false;     // between enterAudio() and exitAudio()
    bool     entered = false;     // the last block got in
    bool     readingSample = false;
    FakeDsp* pushedTo = nullptr;
    int      pushed = 0, computed = 0;      // computed: samples of this block
    const float* next = nullptr;            // where the rest of the block has to go
    bool     note = false;        // this block brings a note
    bool     guarded = false;     // the output guard has run since compute()
};

struct World
{
    std::unique_ptr<PluginForgeProcessor> owned;
    PluginForgeProcessor* p = nullptr;
    bool        keyIsWaiting = false; // an on-screen key was pressed before this block
    Section     section[model::kThreads];
    bool        loadingSample = false;
    model::Touched guard;            // OutputGuard's filter state, which is plain memory
    std::string fault;
    std::optional<bool> readyBeforeCounting;

    // So that a scenario which stopped testing anything says so.
    long played = 0, refused = 0, waited = 0, lowered = 0, swappedMidway = 0, sampled = 0;
};
World w;

FakeDsp* live() { return static_cast<FakeDsp*>(w.p->faustEngine.activeDSP.value); }

// Rule 4.
void checkBelongsTogether(const char* when)
{
    const std::string at = std::string(" (") + when + ")";
    const auto& e = w.p->faustEngine;
    auto* dsp = live();
    if (dsp == nullptr)
        violated("ready with no DSP" + at);
    if (e.dspNumIns.value != dsp->ins || e.dspNumOuts.value != dsp->outs)
        violated("ready with another patch's channel counts" + at);
    size_t labelled = 0;
    for (const auto& info : w.p->paramPool.infoBuffers[(size_t) w.p->paramPool.activeBufferIndex.value])
        if (info.zone != nullptr)
        {
            ++labelled;
            if (! dsp->owns(info.zone) || dsp->controls[(size_t) (info.zone - dsp->zones.get())] != info.label)
                violated("ready with another patch's labels" + at);
        }
    if ((int) labelled != dsp->knobs())
        violated("ready with labels missing" + at);
    if (e.voiceValid.value != dsp->instrument())
        violated("ready with another patch's voice" + at);
    for (auto* zone : { e.voiceGate.value, e.voiceFreq.value, e.voiceGain.value })
        if (zone != nullptr && ! dsp->owns(zone))
            violated("ready with another patch's voice zones" + at);
}

// Rules 3 and 7, and the bookkeeping for the others. Runs after every modelled operation.
void watch(const model::Event& ev)
{
    if (w.p == nullptr)
        return;
    const long seen = sched().exploring ? 1 : 0;     // count only what the search does
    const auto& e = w.p->faustEngine;
    auto& mine = w.section[ev.thread];
    const auto seqCst = [&](const char* what)
    {
        if (ev.order != std::memory_order_seq_cst)
            violated(std::string(what) + " must be seq_cst: with less, each side can miss the other's flag");
    };

    if (ev.where == &e.audioBusy)
    {
        if (ev.op == Op::add)
        {
            seqCst("raising audioBusy");
            mine.counted = true;
        }
        else if (ev.op == Op::sub)
        {
            if (mine.pushedTo != nullptr && mine.pushedTo->instrument() && mine.pushedTo->zone("gate") != 0.0f
                && w.p->faustEngine.currentNote < 0)
                violated("a note sounds that no key can stop");
            if (mine.computed > 0 && ! mine.guarded)
                violated("a block left without going through the output guard");
            mine.counted = mine.in = mine.readingSample = false;
        }
        else
        {
            seqCst("the drain's look at audioBusy");
            if (ev.value != 0)
                w.waited += seen;
        }
    }
    else if (ev.where == &e.ready)
    {
        if (ev.op == Op::load && mine.counted)
        {
            seqCst("enterAudio's look at ready");
            mine.counted = false;
            mine.in = ev.value != 0;
            if (mine.in)
            {
                mine.entered = true;
                checkBelongsTogether("a block starts");
            }
        }
        else if (ev.op == Op::store && ev.value == 0)
        {
            seqCst("lowering ready");
            w.lowered += seen;
            for (const auto& s : w.section)
                w.swappedMidway += s.in ? seen : 0;
        }
        else if (ev.op == Op::store)
            checkBelongsTogether("ready goes up");
    }
    else if (ev.where == &w.p->auditionActive)
    {
        if (ev.thread == kAudio && ev.op == Op::load)
        {
            seqCst("the block's look at auditionActive");
            mine.readingSample = ev.value != 0;
            w.sampled += ev.value != 0 ? seen : 0;
        }
        else if (ev.op == Op::store && ev.value == 0)
            seqCst("lowering auditionActive");
        else if (ev.op == Op::store && w.loadingSample && w.p->auditionPos.value != 0)
            violated("a new sample starts partway through");
    }
    else if (ev.where == &w.p->outputGuard.muted)
    {
        // Every OutputGuard method that touches its filter state touches this first or last.
        if (! w.guard.orderedBeforeNow())
            violated("two threads use OutputGuard's filter state with nothing ordering them");
        w.guard.now();
        mine.guarded = mine.guarded || (mine.in && ev.op == Op::load && mine.computed > 0);
    }
    else if (ev.where == &w.p->matchGain || ev.where == &w.p->loudnessMeter.heard)
    {
        // The compile callback sets gainNow and resets the meter, both plain memory.
        if (ev.thread == kAudio && ! mine.in)
            violated("a block uses the volume match outside enterAudio()/exitAudio()");
    }
    else if (ev.where == &w.p->auditionModeValue)
    {
        // loadAuditionSample sets the mode straight after moving the new sample in.
        if (w.loadingSample && ev.op == Op::store && w.section[kAudio].readingSample)
            violated("the sample was replaced while a block was reading it");
    }
    else
    {
        for (const model::AtomicBase* published : std::initializer_list<const model::AtomicBase*>
                 { &e.activeDSP, &e.dspNumIns, &e.dspNumOuts, &e.voiceGate, &e.voiceFreq, &e.voiceGain,
                   &e.voiceValid, &e.voiceFreqIsKey, &e.voiceGainIsVel, &w.p->paramPool.activeBufferIndex })
        {
            if (ev.where != published)
                continue;
            if (! mine.in && ev.op == Op::load
                && (ev.where == &e.voiceGate || ev.where == &e.voiceFreq || ev.where == &e.voiceGain))
                violated("a note reaches for the patch's zones outside enterAudio()/exitAudio()");
            if (ev.where == &e.activeDSP && live() != nullptr)
                live()->published = true;
            if (ev.op != Op::load)
            {
                for (int t = 0; t < model::kThreads; ++t)
                    if (t != ev.thread && w.section[t].in)
                        violated(std::string("the patch is replaced while the ") + model::kNames[t] + " thread is using it");
            }
            else if (mine.in && ! published->lastWrite.orderedBeforeNow())
                violated("a block reads something that was published without release/acquire");
        }
    }
}

// ── Breaking the protocol on purpose ────────────────────────────────────────
// A property nobody has seen fail is worth little (CLAUDE.md), so each run of this test also
// breaks the engine in these ways and expects to be told. `caught` is part of the message.
struct Fault
{
    const char* name;
    const char* scenario;
    const char* caught;
};
constexpr Fault kFaults[] = {
    { "the swap skips the drain",             "one effect replaces another",         "the patch is replaced while the audio" },
    { "the swap never lowers ready",          "one effect replaces another",         "published without release/acquire" },
    { "enterAudio looks at ready first",      "one effect replaces another",         "published without release/acquire" },
    { "ready goes up before the labels",      "one effect replaces another",         "ready with another patch's labels" },
    { "ready goes up without release",        "one effect replaces another",         "published without release/acquire" },
    { "ready goes down with only release",    "one effect replaces another",         "lowering ready must be seq_cst" },
    { "enterAudio looks with only acquire",   "one effect replaces another",         "enterAudio's look at ready must be seq_cst" },
    { "a refused block stays counted",        "one effect replaces another",         "nobody can run" },
    { "a rate change skips the drain",        "the rate changes while playing",      "isn't ordered before it" },
    { "a new sample skips the drain",         "a sample is replaced while it plays", "the sample was replaced while a block was reading it" },
    { "a new sample leaves the old one on",   "a sample is replaced while it plays", "the sample was replaced while a block was reading it" },
};

constexpr const char* kCrash = "the test itself crashes";

bool tamper(Op op, const void* where, std::memory_order& order, long long& value)
{
    if (! sched().exploring)
        return true;
    auto& e = w.p->faustEngine;
    const int  me    = sched().current;
    const auto fault = [](const char* name) { return w.fault == name; };
    const bool lowersReady  = where == &e.ready && op == Op::store && value == 0;
    const bool looksAtReady = where == &e.ready && op == Op::load && w.section[me].counted;
    const bool drains       = where == &e.audioBusy && op == Op::load;

    if (drains && ((me == kWorker && fault("the swap skips the drain"))
                   || (me == kMessage && (fault("a rate change skips the drain") || fault("a new sample skips the drain")))))
        value = 0;
    else if (lowersReady && fault("the swap never lowers ready"))
        return false;
    else if (lowersReady && fault("ready goes down with only release"))
        order = std::memory_order_release;
    else if (where == &e.ready && op == Op::store && value != 0 && fault("ready goes up without release"))
        order = std::memory_order_relaxed;
    else if (looksAtReady && fault("enterAudio looks with only acquire"))
        order = std::memory_order_acquire;
    else if (where == &e.audioBusy && op == Op::add && fault("enterAudio looks at ready first"))
        w.readyBeforeCounting = e.ready.value;
    else if (looksAtReady && w.readyBeforeCounting.has_value())
        value = *std::exchange(w.readyBeforeCounting, {}) ? 1 : 0;
    else if (where == &w.p->paramPool.activeBufferIndex && op == Op::store && fault("ready goes up before the labels"))
        e.ready.store(true, std::memory_order_release);
    else if (where == &e.audioBusy && op == Op::sub && ! w.section[me].in && fault("a refused block stays counted"))
        return false;
    else if (where == &w.p->auditionActive && op == Op::store && value == 0 && fault("a new sample leaves the old one on"))
        return false;
    return true;
}
} // namespace

void aboutToWriteZone(const FaustEngine::ParamInfo& info)
{
    sched().point(nullptr, true);
    auto* dsp = ownerOf(info.zone);
    if (dsp == nullptr)
        violated("a knob is written into a DSP that has been freed");
    if (dsp->controls[(size_t) (info.zone - dsp->zones.get())] != info.label)
        violated("a knob is written into the wrong control");
    if (dsp->inside >= 0)
        violated("a knob is written while another thread is inside the DSP");
    dsp->touch("writing a knob");
    auto& s = w.section[sched().current];
    if (! s.in)
        violated("a knob is written outside enterAudio()/exitAudio()");
    if (s.pushedTo != nullptr && s.pushedTo != dsp)
        violated("one block wrote knobs into two patches");
    s.pushedTo = dsp;
    ++s.pushed;
}

void FakeDsp::compute(int count, float** in, float** out)
{
    auto& s = w.section[sched().current];
    if (! s.in)
        violated("compute() outside enterAudio()/exitAudio()");
    if (count <= 0 || (s.next != nullptr && out[0] != s.next))
        violated("a block is computed twice, or with a gap");
    s.computed += count;
    s.next = out[0] + count;
    if (s.pushed != knobs())
        violated("a block is played before every knob was written");
    // A note that starts again gets one sample with the gate down first (PF-107).
    if (s.note && instrument() && s.computed == kBlock)
    {
        // The MIDI note is 69. The on-screen keyboard is read after it, so its note wins.
        const auto plays = [this](int note) { return std::abs(zone("freq") - 440.0 * std::pow(2.0, (note - 69) / 12.0)) < 0.1; };
        if (zone("gate") != 1.0f || ! (w.keyIsWaiting ? plays(kKey) : plays(69) || plays(kKey)))
            violated("a block brought a note, and the instrument didn't get it");
    }
    if (oldRateInside)
        violated("a patch plays what it remembers from another sample rate");
    tail = true;
    use("compute", [&]
    {
        if (s.pushedTo != nullptr && s.pushedTo != this)
            violated("the knobs went to one patch and the audio to another");
        for (int ch = 0; ch < outs; ++ch)
            for (int i = 0; i < count; ++i)
                out[ch][i] = 20.0f * (ins > 0 ? in[std::min(ch, ins - 1)][i] : 1.0f);
    });
}

// ── libfaust's side of the header ───────────────────────────────────────────
extern "C" bool startMTDSPFactories() { return true; }
extern "C" const char* getCLibFaustVersion() { return "fake"; }
llvm_dsp_factory* createDSPFactoryFromString(const std::string&, const std::string& code, int, const char*[],
                                             const std::string&, std::string& error, int)
{
    if (code.substr(0, 3) == "bad")
    {
        error = "a syntax error";
        return nullptr;
    }
    auto* f = new FakeFactory();
    f->code = code;
    return f;
}
// Nothing to rewrite, so the engine keeps the factory it has.
std::string writeDSPFactoryToIR(llvm_dsp_factory*) { return {}; }
bool deleteDSPFactory(llvm_dsp_factory* f)
{
    // The instances run code that the factory owns.
    for (const auto* d : liveDsps)
        if (d->madeBy == f)
            violated("a factory is deleted before its DSP");
    delete static_cast<FakeFactory*>(f);
    return true;
}

[[noreturn]] static void notFaked() { violated("the code under test calls a part of libfaust the fake doesn't have"); }
llvm_dsp_factory* readDSPFactoryFromIR(const std::string&, const std::string&, std::string&, int) { notFaked(); }
// Only the helper program's answer is read with this, and the model has no helper beside it.
llvm_dsp_factory* readDSPFactoryFromMachine(const std::string&, const std::string&, std::string&) { notFaked(); }
int llvm_dsp::getNumInputs() { notFaked(); }
int llvm_dsp::getNumOutputs() { notFaked(); }
void llvm_dsp::buildUserInterface(UI*) { notFaked(); }
int llvm_dsp::getSampleRate() { notFaked(); }
void llvm_dsp::init(int) { notFaked(); }
void llvm_dsp::instanceInit(int) { notFaked(); }
void llvm_dsp::instanceConstants(int) { notFaked(); }
void llvm_dsp::instanceResetUserInterface() { notFaked(); }
void llvm_dsp::instanceClear() { notFaked(); }
llvm_dsp* llvm_dsp::clone() { notFaked(); }
void llvm_dsp::metadata(Meta*) { notFaked(); }
void llvm_dsp::compute(int, float**, float**) { notFaked(); }
llvm_dsp_factory::~llvm_dsp_factory() {}
std::string llvm_dsp_factory::getName() { notFaked(); }
std::string llvm_dsp_factory::getTarget() { notFaked(); }
std::string llvm_dsp_factory::getSHAKey() { notFaked(); }
std::string llvm_dsp_factory::getDSPCode() { notFaked(); }
std::string llvm_dsp_factory::getCompileOptions() { notFaked(); }
std::vector<std::string> llvm_dsp_factory::getLibraryList() { notFaked(); }
std::vector<std::string> llvm_dsp_factory::getIncludePathnames() { notFaked(); }
std::vector<std::string> llvm_dsp_factory::getWarningMessages() { notFaked(); }
llvm_dsp* llvm_dsp_factory::createDSPInstance() { notFaked(); }
void llvm_dsp_factory::classInit(int) { notFaked(); }
void llvm_dsp_factory::setMemoryManager(dsp_memory_manager*) { notFaked(); }
dsp_memory_manager* llvm_dsp_factory::getMemoryManager() { notFaked(); }

namespace
{
// ── The threads ─────────────────────────────────────────────────────────────
void waitForWorker()
{
    auto& e = w.p->faustEngine;
    if (e.jobCv.waiting && ! e.hasJob)
        return;
    sched().block("the compile worker to finish",
                  [&e] { return ! e.worker.joinable() || (e.jobCv.waiting && ! e.hasJob && e.jobMutex.owner < 0); });
}

// Rule 5.
void audioBlock(bool withNotes)
{
    auto& s = w.section[kAudio];
    s = {};
    s.note = withNotes;
    juce::AudioBuffer<float> buffer(2, kBlock);
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill(buffer.getWritePointer(ch), 0.5f, kBlock);
    juce::MidiBuffer midi;
    if (withNotes)
        midi.addEvent(juce::MidiMessage::noteOn(1, 69, (juce::uint8) 100), 0);

    w.p->processBlock(buffer, midi);

    if (s.entered)
    {
        ++w.played;
        if (s.computed != kBlock)
            violated("a block got in, and then its patch was not played");
        // compute() is far too loud on purpose, so only the guard can have made this true.
        if (buffer.getMagnitude(0, kBlock) > OutputGuard::kCeiling)
            violated("a block left louder than the output guard allows");
    }
    else
    {
        ++w.refused;
        if (s.computed != 0 || s.pushed != 0)
            violated("a block that didn't get in used the engine");
        if (buffer.getSample(0, kBlock - 1) != 0.5f)
            violated("a block that didn't get in was changed");
    }
}

struct Scenario
{
    const char* name;
    const char* first;                       // the patch that is live at the start, or ""
    int         blocks;                      // that the audio thread plays; 0 for none
    bool        notes;
    std::function<void()> message;           // what the message thread does meanwhile
    const char* endsWith;                    // the patch that must be live at the end
    double      endRate = kRate;
};

constexpr const char* kFx    = "2 2 cutoff drive";
constexpr const char* kOther = "2 2 gain cutoff mix";
constexpr const char* kMono  = "1 1 gain";
constexpr const char* kSynth = "0 2 freq gain gate tone";

juce::File longSample, shortSample;

// Any amount of time can pass before the host or the user does the next thing.
void later() { sched().point(nullptr, true); }

void load(const char* code)
{
    later();
    w.p->loadFaustCode(code, "model");
}
void prepare(double rate)
{
    later();
    w.p->prepareToPlay(rate, kBlock);
}
void loadSample(const juce::File& f)
{
    later();
    w.loadingSample = true;
    w.p->loadAuditionSample(f);
    w.loadingSample = false;
}

// One block with nothing else going on.
void playAlone(bool withNotes)
{
    sched().start(kAudio, [withNotes] { audioBlock(withNotes); });
    sched().finish(kAudio);
    if (! w.section[kAudio].entered)
        violated("the engine turns a block away with no swap going on");
}
void muteAsIfItHadTripped() { w.p->outputGuard.muted.value = true; }

// JUCE holds a lock around both sides of this in the Standalone
// (juce_AudioProcessorPlayer.cpp:363-402), and a VST3 host may not process while it
// activates, so blocks and prepareToPlay never overlap. Loading patches can overlap either.
void restartHost(double rate)
{
    later();
    w.p->releaseResources();
    prepare(rate);
}

// A held note and a tripped guard must not outlive the restart. The patch, and Generate, must.
void restartAnInstrument()
{
    playAlone(true);
    muteAsIfItHadTripped();
    restartHost(kRate);
    if (live() == nullptr || live()->zone("gate") != 0.0f)
        violated("a held note drones on after the host restarts");
    if (live() != nullptr && live()->tail)
        violated("an old tail plays again after the host restarts");
    w.p->pushKeyboardNote(kKey, 100, true);
    w.keyIsWaiting = true;
    if (w.p->outputGuard.muted.value)
        violated("still muted after the host restarts");
    playAlone(true);
    w.keyIsWaiting = false;
    muteAsIfItHadTripped();
    load("2 2 gain cutoff mix");
}

const std::vector<Scenario>& scenarios()
{
    static const std::vector<Scenario> all {
        { "one effect replaces another",      kFx,    2, false, [] { load(kOther); }, kOther },
        { "an instrument becomes an effect",  kSynth, 1, true,  [] { w.p->pushKeyboardNote(kKey, 100, true); load(kFx); }, kFx },
        { "an effect becomes an instrument",  kMono,  1, true,  [] { load(kSynth); }, kSynth },
        { "two loads in a row",               kFx,    1, false, [] { load(kOther); load(kMono); }, kMono },
        { "a load that doesn't compile",      kFx,    1, false, [] { load(kOther); load("bad"); }, nullptr },
        { "the transport stops mid-swap",     kSynth, 1, true,  [] { load(kSynth); later(); w.p->reset(); }, kSynth },
        { "the transport stops while notes play", kSynth, 2, true, [] { later(); w.p->reset(); }, kSynth },
        { "the rate changes while playing",   kFx,    2, false, [] { w.p->faustEngine.prepare(96000.0, kBlock); }, kFx, 96000.0 },
        { "the rate changes mid-swap",        kFx,    0, false, [] { load(kOther); prepare(96000.0); }, kOther, 96000.0 },
        { "the rate changes in the first compile", "", 0, false, [] { load(kFx); prepare(96000.0); }, kFx, 96000.0 },
        { "the host stops and starts",        kFx,    0, false, [] { restartHost(kRate); }, kFx },
        { "the host restarts an instrument",  kSynth, 0, false, restartAnInstrument, kOther },
        { "the host restarts mid-swap",       kFx,    0, false, [] { load(kOther); restartHost(kRate); }, kOther },
        { "a sample is replaced while it plays", kFx, 2, false, [] { loadSample(shortSample); }, kFx },
        { "a sample is replaced mid-swap",    kFx,    1, false, [] { load(kOther); loadSample(shortSample); }, kOther },
        { "the plugin closes mid-swap",       kFx,    0, false, [] { load(kOther); load(kMono); later(); w.owned.reset(); }, nullptr },
    };
    return all;
}

// Rule 6, and one last block to prove the engine still plays.
void checkTheEnd(const Scenario& s)
{
    const auto& e = w.p->faustEngine;
    if (e.audioBusy.value != 0)
        violated("audioBusy is not back to zero");
    auto* dsp = live();
    if (dsp == nullptr || ! e.ready.value)
        violated("a patch compiled and nothing is live at the end");
    if (s.endsWith != nullptr && dsp->code != s.endsWith)
        violated("the newest patch is not the live one");
    if (dsp->rate != (int) s.endRate)
        violated("the live patch runs at " + std::to_string(dsp->rate) + " Hz, not the host's "
                 + std::to_string((int) s.endRate));
    if (liveDsps.size() != 1 || liveFactories != 1)
        violated("an old patch was not freed");
    if (w.p->outputGuard.muted.value)
        violated("the new patch is still muted by the old one's trip");
}

void once(const Scenario& s)
{
    w.p = nullptr;
    for (auto& section : w.section)
        section = {};
    w.guard = {};
    w.readyBeforeCounting = {};
    w.keyIsWaiting = false;
    w.owned = std::make_unique<PluginForgeProcessor>();
    w.p = w.owned.get();
    auto& e = w.p->faustEngine;
    auto& names = sched().names;
    names = { { &e.ready, "ready" }, { &e.audioBusy, "audioBusy" }, { &e.activeDSP, "activeDSP" },
              { &e.compileMutex, "compileMutex" }, { &e.jobMutex, "jobMutex" },
              { &w.p->paramPool.activeBufferIndex, "the labels' index" }, { &w.p->auditionActive, "auditionActive" },
              { &w.p->auditionModeValue, "auditionModeValue" }, { &w.p->metaMutex, "metaMutex" },
              { &w.p->outputGuard.muted, "OutputGuard's muted" } };

    w.p->prepareToPlay(kRate, kBlock);
    if (*s.first != 0)
    {
        load(s.first);
        waitForWorker();
    }
    if (juce::String(s.name).startsWith("a sample"))
    {
        loadSample(longSample);
        w.p->setAuditionMode(PluginForgeProcessor::AuditionMode::Loop);
    }

    if (s.blocks > 0)
        sched().start(kAudio, [&s] { for (int i = 0; i < s.blocks; ++i) audioBlock(s.notes); });
    sched().begin(w.p, sizeof(*w.p));
    s.message();
    if (s.blocks > 0)
        sched().finish(kAudio);
    if (w.owned != nullptr)
        waitForWorker();
    sched().end();

    if (w.owned != nullptr)
    {
        checkTheEnd(s);
        playAlone(s.notes);
    }
    w.owned.reset();
    w.p = nullptr;
    if (! liveDsps.empty() || liveFactories != 0)
        violated("closing the plugin left a patch behind");
}

bool writeSample(const juce::File& f, int samples)
{
    juce::AudioBuffer<float> tone(2, samples);
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill(tone.getWritePointer(ch), 0.25f, samples);
    auto stream = f.createOutputStream();
    std::unique_ptr<juce::AudioFormatWriter> writer(
        stream == nullptr ? nullptr : juce::WavAudioFormat().createWriterFor(stream.get(), kRate, 2, 16, {}, 0));
    if (writer == nullptr)
        return false;
    stream.release();             // now owned by writer (juce_AudioFormat.h:128-130)
    return writer->writeFromAudioSampleBuffer(tone, 0, samples);
}

// One scenario, in every order. Exits with 3 from Scheduler::fail when a property breaks.
int runScenario(const Scenario& s, const std::string& fault)
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    struct Quiet : juce::Logger { void logMessage(const juce::String&) override {} } quiet;
    juce::Logger::setCurrentLogger(&quiet);
    const juce::TemporaryFile a(".wav"), b(".wav");
    longSample  = a.getFile();
    shortSample = b.getFile();
    if (! writeSample(longSample, 4 * kBlock) || ! writeSample(shortSample, kBlock / 2))
    {
        std::printf("cannot write the samples\n");
        return 1;
    }

    if (fault == kCrash)
        std::abort();

    w.fault = fault;
    const char* deeper = std::getenv("PF_SWAP_SWITCHES");
    sched().switches = deeper != nullptr ? std::atoi(deeper) : kSwitches;
    // A loop with no modelled operation in it would never end. Each switch more takes about
    // twenty times as long.
    unsigned limit = 600;
    for (int i = kSwitches; i < sched().switches; ++i)
        limit *= 20;
    alarm(limit);
    sched().after    = watch;
    if (! fault.empty())
        sched().tamper = tamper;
    __sanitizer_set_death_callback([] { sched().printTrace("AddressSanitizer stopped it, see above"); });

    const auto start = juce::Time::getMillisecondCounterHiRes();
    const long orders = sched().explore(s.name, [&s] { once(s); });
    juce::Logger::setCurrentLogger(nullptr);
    std::printf("%6ld orders in %4.1f s: %ld blocks played, %ld turned away, %ld swaps began inside a block\n",
                orders, (juce::Time::getMillisecondCounterHiRes() - start) / 1000.0, w.played, w.refused, w.swappedMidway);

    // If these stop happening, everything above passes and means nothing.
    const bool swapsUnderAudio = s.blocks > 0 && w.lowered > 0;
    const bool samples = juce::String(s.name).startsWith("a sample");
    if ((swapsUnderAudio && (w.refused == 0 || w.swappedMidway == 0 || w.waited == 0))
        || (samples && (w.sampled == 0 || w.waited == 0)))
    {
        std::printf("the orders this scenario is for never came up\n");
        return 1;
    }
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc > 1)
    {
        for (const auto& s : scenarios())
            if (std::string(argv[1]) == s.name)
                return runScenario(s, argc > 2 ? argv[2] : "");
        std::printf("usage: SwapModelTest [<scenario> [<fault>]]\n");
        return 2;
    }

    // Not juce::ChildProcess: it reports 0 for a child that a signal killed
    // (juce_SharedCode_posix.h:1222-1241), so a crash would count as a pass.
    struct Job
    {
        std::string scenario, fault;
        const char* caught;            // null when nothing may be wrong
        std::string output;
        int         status = -1;       // as waitpid gives it

        bool finished(int code) const { return status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == code; }
        bool ok() const
        {
            if (fault == kCrash)
                return WIFSIGNALED(status) && ! finished(0);
            // The count is the last thing a scenario prints, so a child that quits early fails.
            return caught == nullptr ? finished(0) && output.find(" orders in ") != std::string::npos
                                     : finished(3) && output.find(caught) != std::string::npos;
        }
    };
    std::vector<Job> jobs;
    const auto self = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName();
    for (const auto& s : scenarios())
        jobs.push_back({ s.name, "", nullptr, {}, -1 });
    for (const auto& f : kFaults)
        jobs.push_back({ f.scenario, f.name, f.caught, {}, -1 });
    jobs.push_back({ "the host stops and starts", kCrash, "", {}, -1 });

    std::atomic<size_t> next { 0 };
    std::vector<std::thread> pool;
    for (unsigned i = 0; i < std::max(1u, std::thread::hardware_concurrency()); ++i)
        pool.emplace_back([&]
        {
            for (size_t j = next++; j < jobs.size(); j = next++)
            {
                // "exec", so the status is the test's own and not a shell's.
                const auto command = "exec \"" + self.toStdString() + "\" \"" + jobs[j].scenario
                                   + "\" \"" + jobs[j].fault + "\" 2>&1";
                FILE* child = popen(command.c_str(), "re");
                if (child == nullptr)
                    continue;
                char text[4096];
                for (size_t n; (n = std::fread(text, 1, sizeof(text), child)) > 0;)
                    jobs[j].output.append(text, n);
                jobs[j].status = pclose(child);
            }
        });
    for (auto& t : pool)
        t.join();

    std::printf("SwapModelTest -- the patch swap, in every order that takes few forced switches\n\n");
    int failures = 0;
    for (const auto& j : jobs)
    {
        const bool ok = j.ok();
        const auto last = juce::StringArray::fromLines(juce::String(j.output).trimEnd());
        std::printf("  [%s] %s%s\n", ok ? "OK" : "FAIL",
                    j.caught == nullptr ? j.scenario.c_str() : ("broken on purpose, and caught: " + j.fault).c_str(),
                    ok && j.caught == nullptr ? (" -- " + last[last.size() - 1].trim()).toRawUTF8() : "");
        if (! ok)
        {
            ++failures;
            std::printf("wait status 0x%x\n%s\n", (unsigned) j.status, j.output.c_str());
        }
    }
    std::printf("\n%s\n", failures == 0 ? "PASS" : "FAIL");
    std::printf("PF_SUMMARY harness=SwapModelTest checks=%d failures=%d\n", (int) jobs.size(), failures);
    return failures == 0 ? 0 : 1;
}
