#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "PluginProcessor.h"
#include "GenerationProfiles.generated.h"
#include "Subprocess.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// ── PromptTextEditor ────────────────────────────────────────────────────────
// A multi-line prompt box with two custom key bindings:
//   • Cmd/Ctrl+Enter → submit (plain Enter inserts a newline, because the box
//                       runs with setReturnKeyStartsNewLine(true)).
//   • Up-arrow       → recall/CYCLE through prompt history (C6). Intercepted
//                       when the box is empty (first recall) OR when it is
//                       currently showing a just-recalled entry unmodified
//                       (browsingHistory, walks to the next-older entry).
//                       Otherwise Up is normal caret movement.
// Everything else falls through to juce::TextEditor's own editing. Keys verified
// against juce_KeyPress.h (returnKey:191, upKey:198, getKeyCode():109,
// getModifiers():115) and the overridable juce_TextEditor.h keyPressed (:725).
class PromptTextEditor : public juce::TextEditor
{
public:
    std::function<void()> onSubmit;          // Cmd/Ctrl+Enter
    std::function<void()> onRecallHistory;    // Up-arrow while empty

    bool keyPressed(const juce::KeyPress& key) override;

    // Set by PromptPanel right after it programmatically fills the box from
    // history (restoreFromHistory uses setText(..., dontSendNotification), so
    // this flag is untouched by that call) -- true while up-arrow should keep
    // walking to an OLDER entry instead of moving the caret. Cleared the
    // moment the user actually edits the text: unlike our own restore call,
    // TextEditor's onTextChange fires on every REAL keystroke regardless of
    // the notification flag a programmatic setText used, which is what tells
    // a genuine edit apart from a recall (C6).
    void setBrowsingHistory(bool browsing) { browsingHistory = browsing; }

    // NB: no JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR here — this class is a
    // default-constructed member (PromptPanel::promptInput), and the macro's
    // deleted copy-ctor counts as a user-declared constructor, which would
    // suppress the implicit default ctor. juce::TextEditor (via Component) is
    // already non-copyable, so nothing is lost.

private:
    bool browsingHistory = false;
};

// ── PromptPanel ─────────────────────────────────────────────────────────────
// The prompt-entry + generation surface (docs/FLEET.md Wave 1, S2). Owns:
//   • a multi-line prompt box (Cmd/Ctrl+Enter to generate)
//   • the Generate button + the whole generate.py subprocess bridge
//   • a History button (session-local recall of the last prompts)
//   • an indeterminate "Working…" progress animation (juce::Timer @ 30 Hz),
//     shown only while the subprocess is running (overseer FLEET ruling #2a:
//     the one-shot subprocess gives no live attempt count, so this is a pulse,
//     not a real 1-of-3 counter)
//   • the full text of the last failure, which the shell shows
//
// Threading contract (PF-006, fixed 2026-07-25 — was a detached thread):
//
//   * ONE persistent worker thread, OWNED by this panel and JOINED in the
//     destructor. Mirrors FaustEngine's compile worker (PF-003, commit d10f59e),
//     including its single-pending-slot supersede policy.
//   * A single pending job slot. A new Generate REPLACES an un-started request
//     and KILLS the in-flight subprocess, rather than stacking another detached
//     thread on top of it. The old code had no supersede at all: N rapid clicks
//     meant N detached threads, each able to call loadFaustCode() through a raw
//     processor reference, which is what produced the "Segmentation fault (core
//     dumped)" during the 2026-07-24 P6 battery (prompt #7).
//   * Every UI touch still hops to the message thread via
//     SafePointer<PromptPanel> + MessageManager::callAsync. That is still
//     required even with a joined worker: callAsync posted just before the join
//     runs AFTER ~PromptPanel returns, and SafePointer is what makes that safe.
//
// Why the raw PluginForgeProcessor& is now sound. juce_AudioProcessor.cpp:51-57
// asserts the editor is destroyed before its AudioProcessor
// (jassert(activeEditor == nullptr) in ~AudioProcessor). This panel is owned by
// the editor, and the worker cannot outlive this panel because the destructor
// joins it. So processor outlives the worker by construction — which is exactly
// what a DETACHED thread could not guarantee, since it outlived both.
class PromptPanel : public juce::Component,
                    private juce::Timer
{
public:
    explicit PromptPanel(PluginForgeProcessor&);
    ~PromptPanel() override;

    void resized() override;
    void parentHierarchyChanged() override;   // the fonts need the editor's look

    // Message-thread only. The shell routes compile-success / output-guard-mute
    // status text through here, since this panel owns the one status line.
    void setStatus(const juce::String& text);

    // Message-thread only. The full, untruncated text of the last failure. This panel
    // only keeps it: the shell shows it, in the sheet above the bar. Every submit
    // clears it (PF-021), so an old failure never reads as the current result.
    void setError(const juce::String& fullText);
    void clearError();
    std::function<void()> onErrorChanged;
    const juce::String& currentError() const { return errorText; }

    // Message-thread only. Enables/disables "Add" and "Redo" on refineSelector —
    // there is nothing to add to or redo from until a prior source exists. Two
    // call sites, both required: the constructor seeds this from
    // processor.currentSource() (covers a DAW project load and a reopened editor,
    // where onFaustCompileSuccess fires — if at all — before this panel exists),
    // and the shell calls it again from onFaustCompileSuccess so a same-session
    // first generation unlocks the modes without needing a reopen. Deliberately
    // NOT called from this panel's own generation-success handler: at that point
    // loadFaustCode() has only been posted, and currentFaustSource only commits
    // if the JIT compile actually succeeds (PluginProcessor.cpp) — gating here on
    // "LLM returned code" would arm Add after a patch that never went live, and
    // the next Add would send an empty prior_source.
    // If disabling while Add or Redo is selected, forces the selection back to
    // New — the closed box must never keep displaying a mode the user can no
    // longer re-pick from the dropdown.
    void setRefineModesAvailable(bool available);

    // Test-only entry point, so the PF-006 threading contract (supersede,
    // teardown-mid-flight) can be exercised headlessly without synthesising
    // keyboard/mouse events. Mirrors PluginForgeProcessor::currentSourceForTest().
    // Sets the prompt box and submits, exactly as the Generate button does.
    void submitPromptForTest(const juce::String& text);
    void requestRecommendationForTest(const juce::String& text);

    // Like submitPromptForTest, but drives submitPrompt() itself — the Generate/
    // Plan button's onClick — so its refineSelector routing (id 4 "Plan" ->
    // "recommend", everything else -> "generate") is exercised end to end,
    // rather than bypassed by jumping straight to queueRequest("generate").
    void clickGenerateButtonForTest(const juce::String& text);

    // RecommendationPanel routes its explicit review actions back through the
    // same owned worker and subprocess contract as ordinary generation.
    void generateFromRecommendation(const juce::var& plan,
                                    const juce::String& provider,
                                    const juce::String& model);
    void retryRecommendation();
    void generateDirect();

    std::function<void(const juce::var&, const juce::String&, const juce::String&)>
        onRecommendationReady;
    std::function<void(const juce::String&, bool, bool)> onRecommendationFailure;
    std::function<void()> onRecommendationInvalidated;

    // ADR-035 §5/A3b. Queue a post-compile ui_face request on the SAME owned
    // worker generate/recommend already use, rather than a second
    // independent thread. `requestBody` must already carry action="ui_face"
    // and everything generate.py's ui_face dispatch needs (params,
    // is_instrument, prompt, provider/model). A no-op if generate.py hasn't
    // resolved.
    //
    // Priority, relative to a real generate/recommend job:
    //   - A ui_face job is NEVER queued ahead of, or run instead of, a real
    //     job — workerLoop() always drains a pending real job first and, in
    //     doing so, drops a merely-PENDING ui_face job outright (it would be
    //     stale by the time it ran: a fresh generate is about to produce its
    //     own newer compile and its own newer ui_face request anyway).
    //   - A real job ALWAYS preempts a ui_face job that is ALREADY RUNNING —
    //     queueRequest()'s existing unconditional activeChild->kill() covers
    //     this for free, since `activeChild` names whichever subprocess is
    //     actually running, regardless of which kind of job started it.
    //   - Two ui_face requests never preempt each other; a newer one simply
    //     overwrites the pending body (coalescing, same as pendingPrompt) and
    //     runs once the worker is next free. Compiles are seconds apart in
    //     practice, so this is not a real queueing delay.
    // `key` comes back with the answer, so the shell can tell which patch it is for.
    void requestUiFace(const juce::var& requestBody, const juce::String& key);

    // Delivered on the message thread with the parsed ui_face response `var`
    // on completion, or a non-object `var` on ANY failure (bad script,
    // timeout, no JSON, a killed/superseded subprocess). The caller's job is
    // to fall back, never to distinguish failure modes — ADR-035 §5's
    // contract: "additive and non-blocking... never a broken face and never
    // bad audio."
    std::function<void(const juce::String& key, juce::var)> onUiFaceResult;

    // ── A second version of the patch (ADR-049) ──────────────────────────────
    // The shell says which source just went live. If it is the patch the last Generate
    // wrote, another model is asked for its own version, on the same worker and behind
    // everything else. Any other source means that patch is gone, and the request too,
    // unless `load` (see loadFaustCode()) is an earlier one: then it is still coming.
    void patchIsLive(const juce::String& source, int load);

    // Message thread. `first` is the request, with the first patch in `faust_code` and
    // its author in `provider` and `model`. `second` is not an object if there was no
    // answer. Nothing is delivered once the request has been cancelled.
    std::function<void(juce::var first, juce::var second)> onSecondVersion;

    // Test-only. True while the worker thread exists — lets a test assert that a
    // panel which never generated also never spawned a thread.
    bool hasWorkerForTest() const { return worker.joinable(); }

    // Test-only. Current error-region text, for asserting PF-021's clear-on-submit.
    juce::String errorTextForTest() const { return errorText; }
    juce::TextEditor& promptBoxForTest() { return promptInput; }

    // Test-only. The one status line. The shell routes compile-success and
    // output-guard-mute text through setStatus(), so this is where a test reads
    // what the user is actually being told.
    juce::String statusTextForTest() const { return statusLabel.getText(); }

    // Test-only. The Refine selector's state (New/Add/Redo), and a way to set it
    // without a click. ID 1="New", 2="Add", 3="Redo". setSelectedId does not
    // consult isItemEnabled (only the popup's own selectIfEnabled does —
    // juce_ComboBox.cpp), so this works even while setRefineModesAvailable(false)
    // has Add/Redo disabled — deliberately, so a test can drive a mode no mouse
    // click could currently reach.
    int refineModeForTest() const { return refineSelector.getSelectedId(); }
    void clickOptionsButtonForTest() { optionsButton.onClick(); }
    juce::String optionsButtonTextForTest() const { return optionsButton.getButtonText(); }
    bool optionsToggleableForTest() const { return optionsButton.isToggleable(); }
    void setRefineForTest(int id) { refineSelector.setSelectedId(id, juce::sendNotification); }

    // Test-only. Whether Add/Redo are currently selectable — i.e. whether
    // setRefineModesAvailable(true) has ever been called. Reads the widget's own
    // state rather than a bookkeeping flag, so it can't drift from what the UI
    // actually offers.
    bool refineModeAvailableForTest() const { return refineSelector.isItemEnabled(2); }

    // Production accessors, not test-only (ADR-035 §5/A3b): the post-compile
    // ui_face request wants the SAME provider/model/prompt the compile it is
    // reacting to actually used, not a fresh PluginConfig::load() read that
    // could have drifted if the picker changed mid-session. Deliberately
    // separate from the ForTest trio below even though they read the same
    // members -- those are named for what they are (a test escape hatch);
    // these are named for what they are used for.
    juce::String currentProvider() const { return activeProvider; }
    juce::String currentModel() const { return activeModel; }
    void focusPrompt() { promptInput.grabKeyboardFocus(); }

    // ── The bar's height ─────────────────────────────────────────────────────
    // The prompt grows with its text, and the options and the error open above it.
    // The shell lays the panel out at preferredHeight() and re-lays it out on
    // onHeightChanged. collapsedHeight() is the bar at rest, for sizing the window.
    int preferredHeight() const;
    int collapsedHeight() const;
    std::function<void()> onHeightChanged;
    void setOptionsOpen(bool shouldBeOpen);

    // Where the shell paints the level meter, in this panel's coordinates.
    juce::Rectangle<int> meterSlot() const;

    // Every visible part's bounds, for the overlap test.
    std::vector<std::pair<juce::String, juce::Rectangle<int>>> partsForTest() const;

    // Test-only (ADR-032 items 2 & 7). The provider picker's current value ("" for
    // the "auto" item) and the free-text model; setting either fires the same
    // callback a real change does, so a test exercises writeConfigFromPickers().
    juce::String providerForTest() const { return activeProvider; }
    void setProviderForTest(const juce::String& id)
    {
        // sendNotificationSync: ComboBox::setSelectedId dispatches onChange
        // ASYNC by default, so a test that read back without pumping would see
        // the old value. A real dropdown pick calls the listener synchronously.
        for (int i = 1; i <= providerSelector.getNumItems(); ++i)
            if (providerSelector.getItemText(i - 1).equalsIgnoreCase(id)
                || (id.isEmpty() && providerSelector.getItemId(i - 1) == 1))
            {
                providerSelector.setSelectedId(providerSelector.getItemId(i - 1),
                                               juce::sendNotificationSync);
                return;
            }
    }
    juce::String modelForTest() const { return activeModel; }
    void setModelForTest(const juce::String& m)
    {
        modelField.setText(m, juce::sendNotification);
        if (modelField.onFocusLost) modelField.onFocusLost();
    }
    // Which resolveGenerateScript() step produced the runtime path.
    juce::String generateScriptSourceForTest() const { return generateScriptSource; }
    // Which resolvePythonExe() step produced the interpreter ("env"|"config"|"default").
    juce::String pythonExeSourceForTest() const { return pythonExeSource; }
    juce::String pythonExeForTest() const { return pythonExe; }
    // Drives the same load-modify-write + re-resolve the "Paths…" callout does,
    // without constructing the CallOutBox (which needs a modal pump).
    void setRuntimePathsForTest(const juce::String& script, const juce::String& python)
    { applyRuntimePaths(script, python); }
    juce::String runtimeTooltipForTest() const { return runtimeTooltip(); }

    // Test-only. True when the LAST generation attempt (successful or not — a
    // refusal is itself a failure response, generate.py's prior_source_refused)
    // was refused because the prior source overflowed the token budget in
    // surgical (Add) mode.
    bool priorSourceRefusedForTest() const { return lastPriorSourceRefused; }

    // Test-only. The kind selector's selected text (Instrument / Effect) and a way
    // to set it without a click.
    juce::String kindForTest() const { return PF_IS_SYNTH != 0 ? "Instrument" : "Effect"; }
    void setKindForTest(const juce::String& kind)
    {
        if (kind.equalsIgnoreCase(kindForTest()))
            familySelector.setSelectedId(2, juce::sendNotification);
    }
    juce::String familyForTest() const;
    void setFamilyForTest(const juce::String& family);

    // Deterministic prompt-writing hint (queue item 3): the resolved family's
    // prompt_brief, cached alongside the tooltip it's also shown as --
    // ComboBox::getTooltip() is non-const, so this reads the cache rather
    // than the live widget, updated in lockstep by updateAutoFamilyLabel().
    juce::String familyHintForTest() const { return currentFamilyHint; }

    // Test-only. True if the last successful generation reported that the prior
    // source was dropped due to token-budget overflow (generate.py's
    // prior_source_dropped flag, generate.py:381-386).
    bool priorSourceDroppedForTest() const { return lastPriorSourceDropped; }
    // PF-085: remembers a response's `knob_check`, and gives the warning for a patch, or "".
    void noteKnobCheck(const juce::var& response);
    juce::String knobWarning(const juce::String& source) const;

    // Test-only. Number of entries currently in the in-session history list --
    // used to check the persisted-state round trip (C6) without depending on
    // menu text formatting.
    int historyCountForTest() const { return promptHistory.size(); }

    // Test-only (C6). The prompt box's raw current text, and a way to set it
    // WITHOUT submitting -- lets a test simulate "the user is typing
    // something new" so a later recall's effect is observable against text
    // that demonstrably did not come from history. sendNotification (unlike
    // submitPromptForTest's setText) so this fires onTextChange exactly like
    // real typing would, exercising the same reset-the-walk path.
    juce::String promptTextForTest() const { return promptInput.getText(); }
    void setPromptTextForTest(const juce::String& text)
    {
        promptInput.setText(text, juce::sendNotification);
    }

    // Test-only (C6). Drives the SAME callback a real up-arrow key event
    // calls (PromptTextEditor::onRecallHistory) -- not a synthetic KeyPress,
    // since nothing on this machine can synthesize real compositor input
    // (the same limitation STATUS.md's Broken #1 names for the keyboard
    // panel). This exercises the walking-index logic onRecallHistory owns,
    // not PromptTextEditor's own decision about whether to intercept Up in
    // the first place -- that gating is as untestable here as a real
    // keypress is, for the same reason.
    void recallHistoryForTest()
    {
        if (promptInput.onRecallHistory)
            promptInput.onRecallHistory();
    }

private:
    void timerCallback() override;

    void submitPrompt();
    void queueRequest(const juce::String& action, const juce::var& designPlan = {},
                      const juce::String& provider = {}, const juce::String& model = {});
    void updateActionButton();
    void startWorking();
    void stopWorking();
    void showHistoryMenu();
    void pushHistory(const juce::String& prompt);
    void restoreFromHistory(const juce::String& prompt);
    void updateAutoFamilyLabel();
    juce::String selectedFamilyId() const;

    PluginForgeProcessor& processor;

    PromptTextEditor promptInput;
    juce::TextButton  generateButton { "Generate" };
    // Opens the row of set-once choices, and shows the two that matter most.
    struct OptionsButton : juce::TextButton
    {
        void paintButton(juce::Graphics&, bool highlighted, bool down) override;
    };
    OptionsButton     optionsButton;
    bool              optionsOpen = false;

    struct Metrics
    {
        static constexpr int padX = 14, padTop = 10, gap = 6;
        static constexpr int inputMinH = 44, inputMaxH = 104;
        static constexpr int optionsH = 28, statusH = 20;
        static constexpr int meterW = 110, meterH = 6;
        static constexpr int narrowW = 800;   // below this the options button is short
    };
    int  inputHeight() const;
    void notifyIfHeightChanged();
    void updateOptionsLabel();
    std::array<juce::Component*, 6> optionWidgets();

    juce::TextButton  historyButton  { "History" };
    // ADR-032 item 2 / PF-065: opens a CallOutBox to set generate_script_path and
    // python_path in config.json, so a launcher-started DAW never needs a
    // hand-written config or a PLUGINFORGE_* export. A rare set-once affordance,
    // hence a callout rather than a fourth always-visible control row.
    juce::TextButton  pathsButton { juce::String (juce::CharPointer_UTF8 ("Paths\xe2\x80\xa6")) };
    juce::ComboBox    familySelector;
    // Cached alongside familySelector's tooltip -- see familyHintForTest()'s
    // own comment for why this exists rather than reading the widget back.
    juce::String      currentFamilyHint;
    juce::ComboBox    refineSelector;

    // ── ADR-032 v1 items 2 & 7: provider/model picker ───────────────────────
    // providerSelector item 1 == "Provider: auto" (config's active_provider is
    // "", so generate.py's DEFAULT_PROVIDER applies); items 2..6 are the five
    // already-integrated providers, in llm/providers.py registry order. modelField
    // is free text (no discovery API in v1). Both seed from PluginConfig::load()
    // and write it back on change via writeConfigFromPickers().
    juce::ComboBox    providerSelector;
    juce::TextEditor  modelField;

    juce::Label       statusLabel;
    juce::Label       progressLabel;
    juce::String      errorText;

    // ── Fresh vs Refine (PF-020's open residual) ────────────────────────────
    // LoadMode has existed in the processor since 4a84c1c and defaults correctly;
    // the user simply had no way to choose it. The ComboBox below replaces the
    // original single ToggleButton with three modes:
    //   1 = "New"   → LoadMode::Fresh   (fresh generation, no prior source)
    //   2 = "Add"   → LoadMode::Iterate (surgical: prior source is authoritative)
    //   3 = "Redo"  → LoadMode::Iterate (context: prior source is reference)
    // Both "Add" and "Redo" use Iterate mode (keep surviving param values), but
    // differ in how the LLM is framed: surgical (minimal change) vs context
    // (full regeneration with reference).

    // Resolved once in the constructor; invalid juce::File (existsAsFile()==false)
    // if generate.py could not be located.
    juce::File generateScript;

    // PF-078: read once at construction. When set, requestUiFace() is a no-op —
    // the post-compile ui_face LLM call never fires. The UiDesignGallery snapshot
    // harness sets it (UiDesignGallery.cpp) so a headless render never spawns a
    // provider subprocess: resolveGenerateScript() finds the repo's real
    // llm/generate.py, which load_dotenv()s PluginForge/.env, so without this
    // every `check.sh full` gallery run made 24 live requests. Read into a member
    // here, never getenv() per compile.
    bool uiFaceSuppressed = false;

    // ADR-032 v1: read once from ~/.config/pluginforge/config.json at
    // construction, then kept in sync by the picker (writeConfigFromPickers()).
    // Message-thread only; snapshotted into pendingProvider/pendingModel at each
    // submit. Empty == not configured, and the request JSON then omits the field
    // so generate.py's DEFAULT_PROVIDER applies.
    juce::String activeProvider;
    juce::String activeModel;

    // ADR-032 item 7: which resolveGenerateScript() step produced generateScript
    // ("env" | "repo" | "config" | "xdg" | ""). Shown to the user so they can
    // tell which runtime the plugin is talking to.
    juce::String generateScriptSource;

    // The interpreter that runs generate.py, resolved once at construction:
    // PLUGINFORGE_PYTHON env → config.json's python_path → "python3" (PATH).
    // pythonExeSource is "env" | "config" | "default", surfaced in the tooltip
    // for the same reason generateScriptSource is (ADR-032 item 7 / PF-065).
    juce::String pythonExe;
    juce::String pythonExeSource;

    // Load config.json, overwrite active_provider/active_model from the pickers,
    // write it back (preserving the other fields), and keep activeProvider/
    // activeModel in sync for the next submit. Called from the picker callbacks.
    void writeConfigFromPickers();

    // ── PF-065: runtime path affordance ────────────────────────────────────
    // Opens the "Paths…" CallOutBox (generate.py + interpreter, seeded from
    // config.json). applyRuntimePaths() does the load-modify-write and then
    // reresolveRuntime() re-runs both resolvers so the tooltip and the next
    // generation pick up the change without a plugin reload.
    void openPathsCallout();
    void applyRuntimePaths(const juce::String& scriptPath, const juce::String& pythonPath);
    void reresolveRuntime();

    // "runtime: <source> — <path>" for the status-line tooltip (ADR-032 item 7).
    juce::String runtimeTooltip() const;

    // Session-local prompt history, most-recent-first, de-duplicated. Durable
    // history restored from the persisted blob waits on the S1 source/prompt
    // getter (FLEET req #14) — this is the in-session half only.
    juce::StringArray promptHistory;
    static constexpr int kHistoryShown = 5;   // entries offered in the menu
    static constexpr int kHistoryMax   = 20;  // entries retained in the session

    // Message-thread only (C6). -1 = not currently browsing; N = the index
    // into promptHistory the box currently shows, walked one entry OLDER by
    // each up-arrow while PromptTextEditor::browsingHistory holds. Reset to
    // -1 the moment the user edits the recalled text (promptInput.onTextChange).
    int historyBrowseIndex = -1;

    // Backstop for a WEDGED interpreter, not the normal timeout path (PF-019).
    // generate.py owns a self-enforced wall-clock budget (_DEFAULT_GENERATION_BUDGET_S
    // = 100s) sized to finish inside this cap and report a typed reason. Before
    // PF-019 both numbers were 120s, so whichever fired first was a race and the
    // host won four times running in the 2026-07-24 battery — killing the child
    // before it could say why it failed.
    //
    // Keep the invariant: this must stay comfortably ABOVE generate.py's budget
    // plus one faust compile plus interpreter startup (~117s). If you lower it,
    // lower PLUGINFORGE_GENERATION_BUDGET first.
    static constexpr int kSubprocessTimeoutMs = 180 * 1000;

    // Progress-animation state (message thread only).
    bool        isWorking   = false;
    juce::int64 workStartMs = 0;
    float       pulsePhase  = 0.0f;

    // True when the last successful generation had prior_source_dropped in the
    // response JSON (generate.py:381-386). Read by the shell to surface a
    // warning. Reset on every new generation.
    bool        lastPriorSourceDropped = false;

    // Patch -> what breaks in it at some knob setting, in generate.py's words. By patch,
    // because an A/B switch or a reopened project puts another one in. Message thread only.
    std::map<juce::String, juce::String> knobWarnings;

    // True when the last generation in surgical (Add) mode was refused because
    // the prior source exceeded the token budget (generate.py's
    // prior_source_refused flag). Read by the shell to surface an error.
    // Reset on every new generation.
    bool        lastPriorSourceRefused = false;

    // ── Generation worker (PF-006) ──────────────────────────────────────────
    // Mirrors FaustEngine's compile worker (FaustEngine.h "Compile worker",
    // commit d10f59e): persistent thread, single pending slot, joined on
    // teardown. Started lazily on first submit so a panel that never generates
    // never spawns a thread.
    void workerLoop();
    void runGeneration(const juce::String& prompt, juce::uint64 myGeneration,
                       PluginForgeProcessor::LoadMode mode,
                       const juce::String& priorSource,
                       const juce::String& kind,
                       const juce::String& family,
                       const juce::String& refineMode,
                       const juce::String& action,
                       const juce::var& designPlan,
                       const juce::String& provider,
                       const juce::String& model);
    // ADR-035 §5/A3b. Same subprocess shape as runGeneration (request-file,
    // bounded wait+kill, "last line starting with {" scan) but no UI touch
    // (no statusLabel/generateButton) and no per-job stamp: see
    // requestUiFace()'s header comment for why sequencing alone (this worker
    // processes exactly one thing at a time) already makes a generation
    // counter unnecessary here.
    void runUiFace(const juce::var& requestBody, const juce::String& key);
    void runSecondVersion(const juce::var& requestBody, juce::uint64 stamp);

    // One background request: the parsed answer, or a non-object on any failure. Ends
    // early once `unwanted` says so.
    juce::var runQuietly(const juce::var& requestBody, int timeoutMs,
                         const std::function<bool()>& unwanted);
    void shutdownWorker();

    std::thread             worker;
    std::mutex              jobMutex;
    std::condition_variable jobCv;
    juce::String            pendingPrompt;
    juce::uint64            pendingGeneration = 0;   // guarded by jobMutex
    // The load mode AS OF SUBMIT, published under jobMutex with the prompt and
    // the stamp. Deliberately NOT re-read from refineToggle on the worker: the
    // toggle is a message-thread component, reading it from the worker would be a
    // data race, and a user who ticks Refine while a run is in flight means it for
    // the NEXT run, not the one already going. Same reasoning as the `generation`
    // stamp below, which was a real race caught by the PF-006 test.
    PluginForgeProcessor::LoadMode pendingMode
        = PluginForgeProcessor::LoadMode::Fresh;      // guarded by jobMutex
    // A4: processor.currentSource() AS OF SUBMIT, read on the message thread
    // (submitPrompt) before jobMutex is taken -- currentSource() has its own
    // metaMutex and doesn't need to nest with jobMutex, so there is no reason to
    // invent a lock order. Empty when Refine is off, or on for a first
    // generation (nothing to refine yet) -- runGeneration's empty check is what
    // degrades that case to a plain --prompt request rather than sending a
    // hollow prior_source.
    juce::String            pendingPriorSource;       // guarded by jobMutex
    // Kind (instrument/effect) AS OF SUBMIT, same thread/mutex reasoning as
    // pendingPriorSource: read on message thread, published with the job.
    juce::String            pendingKind;              // guarded by jobMutex
    juce::String            pendingFamily;            // guarded by jobMutex
    juce::String            pendingRefineMode;        // guarded by jobMutex
    juce::String            pendingAction { "generate" }; // guarded by jobMutex
    juce::var               pendingDesignPlan;        // guarded by jobMutex
    // provider/model AS OF SUBMIT, published with the job (same thread/mutex
    // reasoning as pendingKind). Precedence (ADR-033): an echoed pin from a
    // `recommend` response overrides the config default; absent a pin, the
    // config's active_provider/active_model (ADR-032 v1) applies; empty ==
    // "not configured" and the request omits the field.
    juce::String            pendingProvider;          // guarded by jobMutex
    juce::String            pendingModel;             // guarded by jobMutex
    bool                    hasJob   = false;
    bool                    stopping = false;   // guarded by jobMutex

    // ADR-035 §5/A3b. A SECOND, lower-priority job kind on this SAME worker
    // (see requestUiFace()'s header comment for the priority rules).
    // Deliberately no pendingUiFaceGeneration stamp: unlike pendingGeneration
    // above, which discriminates ONE `generation` atomic checked mid-flight
    // by runGeneration's stale(), a ui_face job needs no such check —
    // workerLoop() runs at most one job at a time, so by the time a ui_face
    // job is even picked up, any newer one is either what got coalesced into
    // pendingUiFaceBody (nothing stale to detect) or is still sitting
    // pending behind it (hasn't started, nothing to invalidate yet).
    bool                    hasUiFaceJob = false;      // guarded by jobMutex
    juce::var               pendingUiFaceBody;         // guarded by jobMutex
    juce::String            pendingUiFaceKey;          // guarded by jobMutex

    // The patch the last Generate wrote, as the request a second version would need.
    // Message thread. Not an object when there is nothing to ask for.
    juce::var               firstPatch;
    std::mutex              firstMutex;                // held while the worker loads a patch
    int                     firstLoad = 0;             // which load that was; guarded by firstMutex

    // The second version waits behind both other kinds. Every submit and
    // teardown bumps the stamp, and a request whose stamp is old stops within a moment.
    bool                    hasSecondJob = false;      // guarded by jobMutex
    juce::var               pendingSecondBody;         // guarded by jobMutex
    std::atomic<juce::uint64> secondStamp { 0 };

    // The subprocess currently in flight. Registered by runGeneration for exactly
    // as long as the Subprocess lives on the worker's stack, so submit and
    // teardown can KILL it instead of waiting out its 180s cap.
    //
    // kill() is safe from another thread: Subprocess guards the pid with its own
    // lock and never touches the output stream.
    std::mutex          childMutex;
    Subprocess* activeChild = nullptr;

    // Bumped on every submit and on teardown. A run whose stamp no longer matches
    // is superseded and publishes nothing — that is what stops a stale patch
    // overwriting a newer one.
    //
    // SUBTLE: the bump happens INSIDE jobMutex, and the resulting stamp is handed
    // to the worker through pendingGeneration rather than re-read from here at
    // pickup. Re-reading was wrong and the PF-006 test caught it: the worker could
    // wake on hasJob and load `generation` BEFORE submitPrompt's bump landed, so a
    // run compared its own pre-bump stamp against the post-bump value and
    // discarded ITSELF. Publishing the job and its stamp under one lock removes
    // the window. The atomic remains because runGeneration re-reads it to detect
    // *later* supersedes while it is running.
    std::atomic<juce::uint64> generation { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PromptPanel)
};
