#pragma once
#include "PluginProcessor.h"
#include "Subprocess.h"
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

class PromptPanel;

// Runs llm/generate.py, one request at a time, on its own thread. The processor owns it, so
// a generation outlives the window it was asked from: the patch goes live without one, and
// the next window hears how it went.
//
// Threads:
//   * One thread, started by the first request and joined by the destructor. The processor
//     destroys this before anything the thread uses.
//   * A new generation replaces one that hasn't started and kills one that is running, so an
//     older patch can't overwrite a newer one (PF-006).
//   * Everything else public is for the message thread. Results get there with callAsync,
//     through a shared mailbox and not through `this`, which may be gone by then.
class GenerationWorker
{
public:
    explicit GenerationWorker(PluginForgeProcessor& p) : processor(p) {}
    ~GenerationWorker();

    // A Generate or a Plan, with everything read when it was asked for.
    struct Request
    {
        juce::String prompt, action, kind, family, refineMode, priorSource, provider, model;
        PluginForgeProcessor::LoadMode mode = PluginForgeProcessor::LoadMode::Fresh;
        juce::var designPlan;
        juce::File script;
        juce::String python;
        juce::int64 startedMs = 0;
        juce::uint64 number = 0;     // submit() fills this in
    };

    // How it went.
    struct Outcome
    {
        Request request;
        bool ok = false;
        juce::String status, error;  // for the status line, and in full
        juce::var response;          // what generate.py said; not an object if it said nothing
        juce::var firstPatch;        // the request a second version would need, if there can be one
        int stoppedFor = 0;          // the load of the project that stopped it
    };

    void submit(Request);

    // Any thread. Another project was opened: a patch that is still being generated would
    // replace it, so that stops. A plan goes on, since it changes nothing.
    // `load` is the number the project's own patch will have, 0 if it has none.
    void projectOpened(int load);

    // The window that hears the outcome, from now on. If one was missed, it hears that.
    void attach(PromptPanel&);
    // Its generation goes on. What it asked for itself stops: a face, a second version.
    void detach(PromptPanel&);

    // What is being made, or what was made and no window has heard of yet.
    const Request* current() const;
    bool isRunning() const { return mailbox->running.has_value(); }

    // ADR-035 §5. Waits behind a generation, and is dropped by a new one. A newer face
    // replaces one that hasn't started. `done` gets a non-object on any failure.
    using Answer = std::function<void(juce::var)>;
    void askForFace(const juce::var& body, const juce::File& script, const juce::String& python, Answer done);

    // ADR-049. Waits behind both. Any later submit() or call of this cancels it, and then
    // `done` isn't called. A `body` that isn't an object only cancels.
    void askForSecondVersion(const juce::var& body, const juce::File& script, const juce::String& python, Answer done);

    juce::uint64 lastNumber() const { return newest.load(std::memory_order_acquire); }
    // The load that brought the last generated patch, see loadFaustCode().
    int lastLoad();

    bool hasThreadForTest() const { return thread.joinable(); }

    // For a wedged interpreter, not the normal timeout (PF-019). generate.py stops itself
    // after 100 s and says why. Keep this above that budget, plus one compile and the
    // interpreter's start (~117 s): lower PLUGINFORGE_GENERATION_BUDGET first.
    static constexpr int kSubprocessTimeoutMs = 180 * 1000;

private:
    struct Quiet    // a face or a second version
    {
        juce::var body;
        juce::File script;
        juce::String python;
        Answer done;
        juce::uint64 stamp = 0;
    };

    // Message thread only, but for the atomic.
    struct Mailbox
    {
        PromptPanel* window = nullptr;
        std::optional<Request> running;
        std::optional<Outcome> waiting;   // for a window
        std::atomic<juce::uint64> secondStamp { 0 };   // raised to cancel a second version
        void hand();
    };

    void loop();
    void generate(const Request&);
    void face(const Quiet&);
    void secondVersion(const Quiet&);
    juce::var ask(const Quiet&, int timeoutMs, const std::function<bool()>& unwanted);
    void tell(Outcome);
    void startThread();              // holding jobMutex
    void killChild();

    PluginForgeProcessor& processor;
    std::shared_ptr<Mailbox> mailbox = std::make_shared<Mailbox>();

    std::thread             thread;
    std::mutex              jobMutex;       // guards the next five
    std::condition_variable wake;
    std::optional<Request>  nextRequest;
    std::optional<Request>  runningRequest;
    std::optional<Quiet>    nextFace, nextSecond;
    bool                    stopping = false;

    // The number of the last request, or higher once that was stopped. A run with an older
    // one publishes nothing. It is raised under jobMutex and handed over inside the request: a run that read it here
    // when it started could see the number from before its own submit, and discard itself.
    std::atomic<juce::uint64> newest { 0 };
    std::atomic<juce::uint64> faceStamp { 0 };   // raised to cancel a face

    // Held while a patch is handed to the compiler. Taken before jobMutex.
    std::mutex   loadMutex;
    int          generatedLoad = 0;         // guarded by loadMutex
    juce::uint64 loadedNumber = 0;          // whose patch that was; guarded by loadMutex

    // The program that is running. Subprocess::kill() is safe from another thread.
    struct Running;
    std::mutex  childMutex;
    Subprocess* child = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GenerationWorker)
};
