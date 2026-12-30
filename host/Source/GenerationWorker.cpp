#include "GenerationWorker.h"
#include "PromptPanel.h"

// ── ADR-011 `reason` → status line ──────────────────────────────────────────
// PF-019. During the 2026-07-24 P6 battery every failure read the same to the
// user ("LLM error"), so a rate limit that would clear in ten seconds was
// indistinguishable from a wedged run. The reason field makes them distinct, and
// each string here says what to DO, not just what happened.
//
// An unknown or absent reason falls back to the generic text — a newer host must
// keep working against an older generate.py.
//
// retryAfterSeconds (added 2026-08-13, additive per ADR-011's "existing
// consumers are unaffected by an extra key" precedent): the provider's own
// stated wait, from providers.RateLimited.retry_after via generate.py's
// failure dict. 0.0 (absent, or an older generate.py) falls back to the
// original generic wording -- "wait a moment" is honest when there is
// nothing more specific to say.
static juce::String statusForReason(const juce::String& reason, double retryAfterSeconds = 0.0)
{
    if (reason == "rate_limited")
    {
        if (retryAfterSeconds > 0.0)
            return "Rate limited by the provider — try again in "
                 + juce::String(juce::roundToInt(retryAfterSeconds)) + "s.";
        return "Rate limited by the provider — wait a moment and try again.";
    }
    if (reason == "timeout")
        return "Timed out before a valid patch — try a simpler prompt.";
    if (reason == "invalid_faust")
        return "The model's Faust did not compile after 3 attempts (details above).";
    // Deliberately NOT folded into invalid_faust: a truncated program never
    // reached the compiler, the model did nothing wrong, and the useful advice is
    // "ask for something simpler" rather than "the generator produced bad Faust".
    if (reason == "truncated")
        return "The plugin was too large to finish — try asking for something simpler.";
    if (reason == "no_credentials")
        return "No API key for the selected provider (details above).";
    return "LLM error (details above).";
}

GenerationWorker::~GenerationWorker()
{
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        stopping = true;
        nextRequest.reset();
        nextFace.reset();
        nextSecond.reset();
    }
    // First, so a run that is under way discards its result.
    newest.fetch_add(1, std::memory_order_acq_rel);
    killChild();
    wake.notify_all();

    // The thread only ever queues work for the message thread. If it waited for it (callSync,
    // a MessageManagerLock), this would deadlock.
    if (thread.joinable())
        thread.join();
}

void GenerationWorker::startThread()
{
    if (! thread.joinable())
        thread = std::thread([this] { loop(); });
}

void GenerationWorker::killChild()
{
    std::lock_guard<std::mutex> lock(childMutex);
    if (child != nullptr)
        child->kill();
}

// ── Message thread ──────────────────────────────────────────────────────────
void GenerationWorker::submit(Request request)
{
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        request.number = newest.fetch_add(1, std::memory_order_acq_rel) + 1;
        mailbox->running = request;
        mailbox->waiting.reset();
        nextRequest = std::move(request);
        nextFace.reset();      // both are about a patch that is about to be replaced
        nextSecond.reset();
        mailbox->secondStamp.fetch_add(1, std::memory_order_acq_rel);
        startThread();
    }
    killChild();
    wake.notify_one();
}

void GenerationWorker::projectOpened(int load)
{
    std::optional<Request> stopped;
    {
        // Under loadMutex, so a patch is handed over before the project, which then replaces
        // it, or never.
        std::lock_guard<std::mutex> load(loadMutex);
        std::lock_guard<std::mutex> lock(jobMutex);
        stopped = nextRequest ? nextRequest : runningRequest;
        if (! stopped || stopped->action == "recommend" || stopped->number == loadedNumber)
            return;
        nextRequest.reset();
        newest.fetch_add(1, std::memory_order_acq_rel);   // the run sees this within a moment
    }
    juce::MessageManager::callAsync([box = mailbox, request = *stopped, load]
    {
        if (! box->running || box->running->number != request.number)
            return;     // it had just failed by itself, or there is a newer one
        box->running.reset();
        box->waiting = Outcome { request, false, "Stopped generating, because another project was opened.", {}, {}, {}, load };
        box->hand();
    });
}

void GenerationWorker::askForFace(const juce::var& body, const juce::File& script,
                                  const juce::String& python, Answer done)
{
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        nextFace = Quiet { body, script, python, std::move(done), faceStamp.load(std::memory_order_acquire) };
        startThread();
    }
    // Nothing is killed: a generation comes first, and an older face may as well finish.
    wake.notify_one();
}

void GenerationWorker::askForSecondVersion(const juce::var& body, const juce::File& script,
                                           const juce::String& python, Answer done)
{
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        const auto stamp = mailbox->secondStamp.fetch_add(1, std::memory_order_acq_rel) + 1;
        nextSecond.reset();
        if (! body.isObject())
            return;
        nextSecond = Quiet { body, script, python, std::move(done), stamp };
        startThread();
    }
    wake.notify_one();
}

void GenerationWorker::attach(PromptPanel& panel)
{
    mailbox->window = &panel;
    // Later, because the window isn't finished yet.
    if (mailbox->waiting)
        juce::MessageManager::callAsync([box = mailbox] { box->hand(); });
}

void GenerationWorker::detach(PromptPanel& panel)
{
    if (mailbox->window != &panel)
        return;     // another window has taken over
    mailbox->window = nullptr;

    std::lock_guard<std::mutex> lock(jobMutex);
    nextFace.reset();
    nextSecond.reset();
    faceStamp.fetch_add(1, std::memory_order_acq_rel);
    mailbox->secondStamp.fetch_add(1, std::memory_order_acq_rel);
}

const GenerationWorker::Request* GenerationWorker::current() const
{
    return mailbox->running ? &*mailbox->running : mailbox->waiting ? &mailbox->waiting->request : nullptr;
}

void GenerationWorker::Mailbox::hand()
{
    if (window != nullptr && waiting)
        window->generationEnded(*std::exchange(waiting, std::nullopt));
}

int GenerationWorker::lastLoad()
{
    std::lock_guard<std::mutex> lock(loadMutex);
    return generatedLoad;
}

// ── The thread ──────────────────────────────────────────────────────────────
void GenerationWorker::tell(Outcome outcome)
{
    juce::MessageManager::callAsync([box = mailbox, outcome = std::move(outcome)]
    {
        if (box->running && box->running->number == outcome.request.number)
            box->running.reset();
        box->waiting = outcome;
        box->hand();
    });
}

void GenerationWorker::loop()
{
    for (;;)
    {
        std::optional<Request> request;
        std::optional<Quiet> quietFace, second;
        {
            std::unique_lock<std::mutex> lock(jobMutex);
            wake.wait(lock, [this] { return nextRequest || nextFace || nextSecond || stopping; });
            if (stopping)
                return;
            if (nextRequest)   request   = runningRequest = std::exchange(nextRequest, std::nullopt);
            else if (nextFace) quietFace = std::exchange(nextFace, std::nullopt);
            else               second    = std::exchange(nextSecond, std::nullopt);
        }

        // One at a time, and nothing else in the plugin starts a program: two threads
        // starting one at once hung EditorSessionTest (ADR-035).
        if (request)        generate(*request);
        else if (quietFace) face(*quietFace);
        else                secondVersion(*second);

        std::lock_guard<std::mutex> lock(jobMutex);
        runningRequest.reset();
    }
}

// Registers a program for as long as it exists, so killChild() can reach it. From before
// it starts, or there would be a moment when it couldn't.
struct GenerationWorker::Running
{
    Running(GenerationWorker& w, Subprocess& program) : worker(w)
    {
        std::lock_guard<std::mutex> lock(worker.childMutex);
        worker.child = &program;
    }
    ~Running()
    {
        std::lock_guard<std::mutex> lock(worker.childMutex);
        worker.child = nullptr;
    }
    GenerationWorker& worker;
};

namespace
{
// The request file. Always "\n": replaceWithText's default is "\r\n".
bool writeRequest(const juce::File& file, const juce::var& body)
{
    return file.replaceWithText(juce::JSON::toString(body, /* allOnOneLine */ true), false, false, "\n");
}

// generate.py prints one line of JSON, but stderr can be mixed in: the last line that starts with '{'.
juce::String answerIn(const juce::String& raw)
{
    juce::String found;
    for (auto& line : juce::StringArray::fromLines(raw))
        if (const auto trimmed = line.trim(); trimmed.startsWith("{"))
            found = trimmed;
    return found;
}
}

void GenerationWorker::face(const Quiet& job)
{
    // One model call without a compile (llm/ui_face.py), so a shorter wait.
    const auto result = ask(job, 45 * 1000, [this, &job]
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        return nextRequest || stopping || faceStamp.load(std::memory_order_acquire) != job.stamp;
    });
    juce::MessageManager::callAsync([done = job.done, result] { done(result); });
}

void GenerationWorker::secondVersion(const Quiet& job)
{
    const auto cancelled = [this, &job] { return mailbox->secondStamp.load(std::memory_order_acquire) != job.stamp; };
    const auto stopped   = [this, &cancelled]
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        return stopping || cancelled();
    };
    const auto result = ask(job, 300 * 1000, stopped);   // llm/CONTRACT.md
    juce::MessageManager::callAsync([box = mailbox, stamp = job.stamp, done = job.done, result]
    {
        if (box->secondStamp.load(std::memory_order_acquire) == stamp)
            done(result);
    });
}

juce::var GenerationWorker::ask(const Quiet& job, int timeoutMs, const std::function<bool()>& unwanted)
{
    juce::TemporaryFile requestFile(".json");
    if (! writeRequest(requestFile.getFile(), job.body))
        return {};

    Subprocess program;
    const Running running { *this, program };

    // Checked after registering: a kill before that reached nothing.
    if (unwanted())
        return {};
    if (! program.start({ job.python, job.script.getFullPathName(), "--request-file",
                          requestFile.getFile().getFullPathName() },
                        Subprocess::wantStdOut | Subprocess::wantStdErr))
        return {};

    // In short steps, because a kill that lands between the check above and start() reaches
    // nothing either, and this can take minutes.
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMs;
    while (! program.waitForProcessToFinish(100))
        if (unwanted() || juce::Time::getMillisecondCounterHiRes() >= deadline)
        {
            program.kill();
            return {};
        }

    // A killed program looks finished here, but one that it started itself may live on and
    // hold the pipe open, and reading would wait for that.
    if (unwanted())
        return {};

    return juce::JSON::parse(answerIn(program.readAllProcessOutput()));
}

void GenerationWorker::generate(const Request& request)
{
    // Replaced by a newer one, or the plugin is closing: nobody wants the result.
    const auto stale = [&] { return newest.load(std::memory_order_acquire) != request.number; };
    const auto fail  = [&](const juce::String& status, const juce::String& error, const juce::var& response = {})
    { tell({ request, false, status, error, response, {} }); };

    juce::TemporaryFile requestFile(".json");
    Subprocess program;
    const Running running { *this, program };
    if (stale())
        return;

    auto* fields = new juce::DynamicObject();
    const juce::var body(fields);
    fields->setProperty("prompt", request.prompt);
    fields->setProperty("action", request.action);
    fields->setProperty("prior_source", request.priorSource);
    fields->setProperty("kind", request.kind);
    fields->setProperty("family", request.family);
    fields->setProperty("refine_mode", request.refineMode);
    if (request.designPlan.isObject()) fields->setProperty("design_plan", request.designPlan);
    // Left out when empty: generate.py's own default only applies to a missing key.
    if (request.provider.isNotEmpty()) fields->setProperty("provider", request.provider);
    if (request.model.isNotEmpty())    fields->setProperty("model", request.model);

    // No shell sees the prompt: it goes in the file, or as one argument if that can't be
    // written. Then the prompt is all that goes, which is a patch from scratch.
    juce::StringArray argv { request.python, request.script.getFullPathName() };
    if (writeRequest(requestFile.getFile(), body))
        argv.addArray({ "--request-file", requestFile.getFile().getFullPathName() });
    else
        argv.addArray({ "--prompt", request.prompt });

    if (! program.start(argv, Subprocess::wantStdOut | Subprocess::wantStdErr))
        return fail("Error: failed to start " + request.python + ".",
                    "Failed to start interpreter: " + request.python);

    // Bounded, because reading alone waits for as long as the program lives. In short steps
    // for the same reason as in ask().
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + kSubprocessTimeoutMs;
    while (! program.waitForProcessToFinish(100))
    {
        const bool late = juce::Time::getMillisecondCounterHiRes() >= deadline;
        if (! late && ! stale())
            continue;
        program.kill();
        if (stale())
            return;
        const juce::String seconds(kSubprocessTimeoutMs / 1000);
        return fail("Error: generator wedged (killed at " + seconds + "s).",
                    "The generator did not exit within " + seconds + "s and was killed.\n\n"
                    "This is the backstop, not the normal timeout path — generate.py "
                    "budgets itself to finish well inside this window and report why. "
                    "Reaching here means the interpreter itself is wedged: check that "
                    "PLUGINFORGE_PYTHON points at a working python3, and that "
                    "llm/generate.py is not waiting on stdin.");
    }
    const int exitCode = program.getExitCode();

    // A killed program also looks finished. Without this, a replaced run would report an
    // error over the one that replaced it.
    if (stale())
        return;

    const auto raw  = program.readAllProcessOutput();
    const auto line = answerIn(raw);
    if (line.isEmpty())
        // The child says 255 when it can't run the program at all (Subprocess::start).
        return fail(exitCode == 255 && raw.isEmpty()
                        ? "Can't run " + request.python + ". Install Python 3.11 or newer, then run install.sh again."
                        : raw.contains("ModuleNotFoundError")
                            ? juce::String("Python is missing packages that generation needs. Run install.sh again.")
                            : "Error: generator produced no result (exit " + juce::String(exitCode) + ").",
                    "No JSON in generator output (exit code " + juce::String(exitCode) + ") — full output:\n\n" + raw);

    const auto response = juce::JSON::parse(line);
    if (! response.isObject())
        return fail("Error: malformed generator payload.",
                    "Malformed JSON object from generator (exit code " + juce::String(exitCode) + ") — raw output:\n\n" + raw);

    // llm/CONTRACT.md says what is in it. An older generate.py leaves fields out.
    const bool success = response.getProperty("success", false);
    const auto error   = response.getProperty("error", {}).toString();
    const auto reason  = response.getProperty("reason", {}).toString();
    const auto fix     = response.getProperty("fix", {}).toString();   // the one thing to do (llm/setup_check.py)

    if (request.action == "recommend")
    {
        if (success && response.getProperty("recommendation", {}).isObject())
            return tell({ request, true, "Recommendation ready - review below.", {}, response, {} });
        return fail(reason == "target_mismatch" ? juce::String("Wrong Incant Audio target.")
                                                : fix.isNotEmpty() ? fix : juce::String("Recommendation failed."),
                    error.isNotEmpty() ? error : juce::String("Recommendation failed with no error text."), response);
    }

    const auto faustCode = response.getProperty("faust_code", {}).toString();
    if (! success || faustCode.isEmpty())
        // A refused Add is reason "error", but there is one thing to do about it.
        return fail(static_cast<bool>(response.getProperty("prior_source_refused", false))
                        ? juce::String("Prior patch too large for Add - choose Redo, or simplify the patch.")
                        : fix.isNotEmpty() ? fix
                                           : statusForReason(reason, response.getProperty("retry_after", 0.0)),
                    (error.isNotEmpty() ? error : juce::String("Generation failed with no error text."))
                        + (exitCode != 0 ? "\n\n(Process exited with status code " + juce::String(exitCode) + ")"
                                         : juce::String()),
                    response);

    // A new patch can have a second version, so its request is kept, with what the answer
    // added. Add and Redo change a patch the user already has: those get none.
    Outcome made { request, true, "JIT compiling: " + faustCode.substring(0, 40) + "...", {}, response, {} };
    if (const auto author = response.getProperty("provider", {}).toString();
        request.mode == PluginForgeProcessor::LoadMode::Fresh && author.isNotEmpty())
    {
        fields->setProperty("action", "alternate");
        fields->setProperty("faust_code", faustCode);
        fields->setProperty("provider", author);
        fields->setProperty("model", response.getProperty("model", {}).toString());
        made.firstPatch = body;
    }

    // Told before the compile starts: a quick compile could report first, and this would
    // then overwrite "Ready" and bring the warnings too late. Under the lock, so that by
    // then lastLoad() is this load.
    std::lock_guard<std::mutex> lock(loadMutex);
    // The last moment to find out that a newer one came (PF-006), or a project.
    if (stale())
        return;
    loadedNumber = request.number;
    tell(std::move(made));
    generatedLoad = processor.loadFaustCode(faustCode, request.prompt, request.mode,
                                            response.getProperty("family", request.family).toString(),
                                            response.getProperty("family_source", "explicit").toString());
}
