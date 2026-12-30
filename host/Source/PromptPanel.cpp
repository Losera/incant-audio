#include "PromptPanel.h"
#include "Theme.h"
#include "ForgeLookAndFeel.h"   // resolveThemeFont -- see its header comment
#include "PluginConfig.h"       // ADR-032 v1: provider/model + generate.py path
#include <thread>
#include <cmath>
#include <optional>

// ── PromptTextEditor ────────────────────────────────────────────────────────
bool PromptTextEditor::keyPressed(const juce::KeyPress& key)
{
    // Cmd/Ctrl+Enter submits. Verified: KeyPress::getKeyCode() (juce_KeyPress.h:109),
    // getModifiers() (:115), returnKey (:191); ModifierKeys::isCommandDown()
    // (juce_ModifierKeys.h:68) / isCtrlDown() (:108). Accept either so the same
    // build feels native on macOS (Cmd) and Linux/Windows (Ctrl).
    if (key.getKeyCode() == juce::KeyPress::returnKey
        && (key.getModifiers().isCommandDown() || key.getModifiers().isCtrlDown()))
    {
        if (onSubmit)
            onSubmit();
        return true;   // consumed — do NOT also insert a newline
    }

    // Up-arrow recalls/cycles through history (upKey :198, C6): intercepted when
    // the box is empty (first recall) OR it is still showing an unmodified
    // recalled entry (browsingHistory -- see the header comment). Otherwise Up
    // is normal caret movement.
    if (key.getKeyCode() == juce::KeyPress::upKey && (getText().isEmpty() || browsingHistory)
        && onRecallHistory)
    {
        onRecallHistory();
        return true;
    }

    return juce::TextEditor::keyPressed(key);
}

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

// ── generate.py resolution (PF-065) ─────────────────────────────────────────
// External linkage (no `static`) so PromptPanelPathResolutionTest can
// forward-declare and exercise it directly, without constructing a full
// PromptPanel/PluginForgeProcessor. binaryDir/homeDir default to the real
// locations in production; tests override both with scratch directories so
// the walk-upward and XDG-default steps can be exercised in isolation from
// this actual repo (whose real llm/generate.py would otherwise mask a test
// aimed at steps 2/3, since the test binary is built inside this tree).
//
// Four steps, in order:
//   1. PLUGINFORGE_LLM_SCRIPT env override — always wins when set.
//   2. Walk upward from the loaded binary looking for a sibling llm/generate.py.
//      Verified against the real layouts (2026-07-19): dev Standalone binary
//      sits at host/build/PluginForgeHost_artefacts/<config>/Standalone/ (repo
//      root is 5 levels up), dev VST3 binary at .../VST3/PluginForge
//      Host.vst3/Contents/<arch>/ (repo root is 8 levels up). Correct for a
//      dev-tree or in-tree build; an *installed* bundle (e.g. ~/.vst3, or a
//      dev build copied there by CMake's COPY_PLUGIN_AFTER_BUILD) has no repo
//      above it, so every step of this walk misses.
//   3. The path in ~/.config/pluginforge/config.json's generate_script_path,
//      when set (ADR-032 v1). This sits BEFORE the XDG step deliberately: it is
//      the one source a user can point at a known-good runtime by hand, so it
//      must beat a stale XDG install (PF-071 — a launcher-started DAW falling
//      through to an outdated ~/.local/share/pluginforge runtime).
//   4. The location `install.sh` writes to (docs/distribution.md):
//      $XDG_DATA_HOME/pluginforge/llm/generate.py, else
//      ~/.local/share/pluginforge/llm/generate.py. Added for PF-065: the
//      packaged install already places the runtime at this fixed, documented
//      path and only THEN asks the user to export PLUGINFORGE_LLM_SCRIPT
//      pointing at it (`install.sh`'s printed instruction) — nothing
//      previously checked that path directly, so a DAW that doesn't inherit
//      the env var (e.g. launched from a desktop icon, confirmed in REAPER)
//      reported "generate.py not found" even though the script was sitting
//      exactly where the installer put it.
//
// NOT fixed by this: the dev-inner-loop case (a CMake-copied build at
// ~/.vst3 without ever having run install.sh) still has no repo above it and
// no XDG-installed runtime, so it still requires exporting
// PLUGINFORGE_LLM_SCRIPT before launching the DAW — the same "supported
// mechanism" this function's step 1 already names. See docs/BUGS.md PF-065.
//
// External linkage (no `static`) and the config passed explicitly so
// PromptPanelPathResolutionTest can inject scratch directories AND a scratch
// config without touching the real ~/.config. The PromptPanel constructor
// passes PluginConfig::load().
//
// `resolvedVia` (ADR-032 item 7): when non-null, receives a short tag naming
// which of the four steps actually resolved — "env" | "repo" | "config" | "xdg",
// or "" when nothing resolved. PromptPanel surfaces it so a user can see which
// runtime the plugin is talking to (the fourth resolution source PF-065 added
// is only defensible if the plugin can say which one it used — the ADR's own
// adversarial critique).
juce::File resolveGenerateScript(const juce::File& binaryDir,
                                 const juce::File& homeDir,
                                 const PluginConfig& config,
                                 juce::String* resolvedVia)
{
    const auto note = [resolvedVia](const char* tag) { if (resolvedVia != nullptr) *resolvedVia = tag; };

    auto envScript = juce::SystemStats::getEnvironmentVariable(
        "PLUGINFORGE_LLM_SCRIPT", "");
    if (envScript.isNotEmpty())
    {
        note("env");
        return juce::File(envScript);
    }

    auto dir = binaryDir;
    for (int depth = 0; depth < 10; ++depth)
    {
        auto candidate = dir.getChildFile("llm").getChildFile("generate.py");
        if (candidate.existsAsFile())
        {
            note("repo");
            return candidate;
        }
        dir = dir.getParentDirectory();
    }

    // config.json's generate_script_path — before XDG, so it beats a stale
    // install (PF-071). A configured path that does not exist is not silently
    // skipped-and-forgotten: it still falls through to step 4, but the value
    // the user set is the one submitPrompt() will name if nothing resolves.
    if (config.generateScriptPath.isNotEmpty())
    {
        juce::File configured(config.generateScriptPath);
        if (configured.existsAsFile())
        {
            note("config");
            return configured;
        }
    }

    auto xdgDataHome = juce::SystemStats::getEnvironmentVariable("XDG_DATA_HOME", "");
    auto dataHome = xdgDataHome.isNotEmpty()
        ? juce::File(xdgDataHome)
        : homeDir.getChildFile(".local/share");
    auto installedCandidate = dataHome.getChildFile("pluginforge")
                                   .getChildFile("llm")
                                   .getChildFile("generate.py");
    if (installedCandidate.existsAsFile())
    {
        note("xdg");
        return installedCandidate;
    }

    // Not found by any step: return an invalid juce::File. submitPrompt()
    // surfaces "generate.py not found" with the (empty) path in the UI.
    note("");
    return {};
}

// Which Python interpreter runs generate.py. Three steps, in order:
//   1. PLUGINFORGE_PYTHON env override — the pre-ADR-032 mechanism, kept first
//      so an existing dev/venv setup is unaffected.
//   2. config.json's python_path (ADR-032 v1 / PF-065), when it names a file
//      that exists. A launcher-started DAW inherits no venv on PATH and no env
//      var, so install.sh writes this to the runtime's own interpreter. A
//      configured path that is not there falls through rather than hard-failing
//      the child-process start.
//   3. "python3" — resolved by the OS PATH search, the historical default.
// `resolvedVia` receives "env" | "config" | "default". External linkage +
// explicit config for PromptPanelPathResolutionTest, exactly like the function
// above.
juce::String resolvePythonExe(const PluginConfig& config, juce::String* resolvedVia)
{
    const auto note = [resolvedVia](const char* tag) { if (resolvedVia != nullptr) *resolvedVia = tag; };

    auto envPython = juce::SystemStats::getEnvironmentVariable("PLUGINFORGE_PYTHON", "");
    if (envPython.isNotEmpty())
    {
        note("env");
        return envPython;
    }

    if (config.pythonPath.isNotEmpty() && juce::File(config.pythonPath).existsAsFile())
    {
        note("config");
        return config.pythonPath;
    }

    note("default");
    return "python3";
}

// ── PromptPanel ─────────────────────────────────────────────────────────────
PromptPanel::PromptPanel(PluginForgeProcessor& p)
    : processor(p)
{
    // Multi-line prompt. setMultiLine(true, wrap) (juce_TextEditor.h:78);
    // setReturnKeyStartsNewLine(true) (:92) so plain Enter inserts a newline and
    // Cmd/Ctrl+Enter (handled in PromptTextEditor) is the submit gesture;
    // setScrollbarsShown(true) (:156) for prompts taller than the box.
    addAndMakeVisible(promptInput);
    promptInput.setMultiLine(true, true);
    promptInput.setReturnKeyStartsNewLine(true);
    promptInput.setScrollbarsShown(true);
    promptInput.setTextToShowWhenEmpty(
        juce::String(juce::CharPointer_UTF8(
           #if JUCE_MAC
            "Describe your plugin\xe2\x80\xa6  (Cmd+Enter to generate)"
           #else
            "Describe your plugin\xe2\x80\xa6  (Ctrl+Enter to generate)"
           #endif
            )),
        Theme::textSecondary);
    promptInput.onSubmit        = [this] { submitPrompt(); };
    promptInput.onRecallHistory = [this]
    {
        if (promptHistory.isEmpty())
            return;
        // First press (index -1): jump to the newest entry. Each further
        // press while browsingHistory holds walks one entry OLDER; clamped at
        // the oldest retained entry rather than wrapping, so repeated Up
        // presses settle instead of cycling back to something already seen.
        if (historyBrowseIndex + 1 < promptHistory.size())
            ++historyBrowseIndex;
        restoreFromHistory(promptHistory[historyBrowseIndex]);
    };
    // ONE std::function slot, TWO independent reasons to run on every text
    // change -- main's family Auto-label needs the live prompt text, and C6's
    // history-walk needs to know a REAL edit (as opposed to our own
    // dontSendNotification recall writes) happened, ending the browse (see
    // PromptTextEditor.h's browsingHistory comment). Discovered during the
    // 2026-08-13 merge as a collision `git merge` cannot see: both sides
    // assigned onTextChange at different insertion points, so nothing
    // conflicted -- the second assignment would have silently overwritten the
    // first at runtime, with no build error and only a maybe-test-failure
    // depending on which side lost. Combined here rather than left as two
    // statements precisely so a future editor cannot split them apart again.
    promptInput.onTextChange = [this]
    {
        updateAutoFamilyLabel();
        historyBrowseIndex = -1;
        promptInput.setBrowsingHistory(false);
        if (onRecommendationInvalidated) onRecommendationInvalidated();
        notifyIfHeightChanged();
    };

    // Seed from the processor -- the persisted source of truth since C6, same
    // relationship PluginEditor.cpp's applyControlStyle() has to
    // processor.uiStyle(). Covers a DAW project load: setStateInformation
    // typically runs before the editor (and this panel) is even constructed.
    promptHistory = processor.promptHistorySnapshot();

    // ADR-032 v1: one config read at construction. Feeds both generate.py
    // resolution (step 3) and the provider/model published with each job.
    // A prompt or family change never re-reads it — active provider/model is
    // an application preference captured per generation, not patch state.
    const PluginConfig config = PluginConfig::load();
    activeProvider = config.activeProvider;
    activeModel    = config.activeModel;

    // Resolution order — see resolveGenerateScript() above the constructor for
    // the config-file step (PF-071) and the XDG step (PF-065). generateScriptSource
    // records which step won, for the status-line tooltip (ADR-032 item 7).
    generateScript = resolveGenerateScript(
        juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory(),
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        config,
        &generateScriptSource);

    // Same resolution shape for the interpreter (PF-065): env → config → python3.
    // Resolved once here, not per generation, so the tooltip and runGeneration
    // agree and neither re-reads the environment on the worker thread.
    pythonExe = resolvePythonExe(config, &pythonExeSource);

    // PF-078: one env read, into a member. See the field's header comment.
    uiFaceSuppressed = juce::SystemStats::getEnvironmentVariable(
                           "PLUGINFORGE_NO_UI_FACE", {}).isNotEmpty();

    addAndMakeVisible(generateButton);
    generateButton.onClick = [this] { submitPrompt(); };
    generateButton.setColour(juce::TextButton::buttonColourId,  Theme::accent);
    generateButton.setColour(juce::TextButton::textColourOffId, Theme::background);

    addAndMakeVisible(historyButton);
    historyButton.onClick = [this] { showHistoryMenu(); };

    addAndMakeVisible(pathsButton);
    pathsButton.setTooltip(
        "Set where llm/generate.py lives and which Python runs it. Written to "
        "~/.config/pluginforge/config.json so a DAW started from a desktop "
        "launcher finds the runtime without any PLUGINFORGE_* variable (PF-065).");
    pathsButton.onClick = [this] { openPathsCallout(); };

    // Host role is fixed by the VST/JUCE target. Families are selectable only
    // within that role; Auto's deterministic result remains visible while typing.
    familySelector.addItem("Auto", 1);
    if (PF_IS_SYNTH != 0)
    {
        familySelector.addItem("Synth", 2);
        familySelector.addItem("Drum Synth", 3);
        familySelector.addItem("Generator / Drone", 4);
    }
    else
    {
        familySelector.addItem("Effect", 2);
        familySelector.addItem("Granular Effect", 3);
    }
    familySelector.setSelectedId(1, juce::dontSendNotification);
    familySelector.setTooltip("Generation family. Auto resolves deterministically from the prompt.");
    familySelector.onChange = [this]
    {
        updateAutoFamilyLabel();
        if (onRecommendationInvalidated) onRecommendationInvalidated();
    };
    addAndMakeVisible(familySelector);
    if (processor.currentFamilySource() == "explicit")
        setFamilyForTest(processor.currentFamily());
    updateAutoFamilyLabel();

    // ── Refine selector (New / Add / Redo) ──────────────────────────────────────
    // Replaces the original single ToggleButton with three semantically distinct
    // modes. Both "Add" (surgical) and "Redo" (context) send the prior source,
    // but differ in how the LLM is framed (generate.py's refine_mode field).
    // "New" is the default: fresh generation, no prior source, LoadMode::Fresh.
    refineSelector.addItem("New", 1);
    refineSelector.addItem("Add", 2);
    refineSelector.addItem("Redo", 3);
    // "Plan" (ADR-033): opt-in pre-generation design review. The ONLY mode that
    // routes to the `recommend` action; New/Add/Redo all generate directly.
    refineSelector.addItem("Plan", 4);
    refineSelector.setSelectedId(1, juce::dontSendNotification); // default = New
    // Seeded from the processor's source of record, NOT hardcoded false: a DAW
    // restores state (PluginProcessor::setStateInformation) before createEditor
    // ever runs, so a project reopened with a live patch must offer Add/Redo from
    // the first frame, not just after the NEXT same-session generation. See
    // setRefineModesAvailable's header comment for the second call site
    // (onFaustCompileSuccess) this pairs with.
    setRefineModesAvailable(processor.currentSource().isNotEmpty());
    refineSelector.setTooltip(
        "New: fresh plugin - knobs reset to the new patch's own defaults.\n"
        "Add: surgical change to the current patch - preserves structure, changes only the delta.\n"
        "Redo: regenerate with the current patch as context - may restructure freely.\n"
        "Plan: review an editable design (modules, controls) before generating - two LLM calls.");
    addAndMakeVisible(refineSelector);
    refineSelector.onChange = [this]
    {
        updateActionButton();
        if (onRecommendationInvalidated) onRecommendationInvalidated();
    };
    updateActionButton();

    // ── Provider / model picker (ADR-032 v1 item 2) ────────────────────────────
    // Item 1 = "auto": config's active_provider stays "" and the request omits
    // the field, so generate.py's DEFAULT_PROVIDER (env / registry) decides.
    // Items 2..6 are the five already-integrated providers, IN llm/providers.py
    // REGISTRY ORDER. There is no generated providers header (unlike
    // GenerationProfiles.generated.h); adding a sixth adapter in providers.py
    // means adding it here too. Anthropic is offered but stays gated on the
    // Python side (PaidProviderError unless PLUGINFORGE_ALLOW_PAID=1) — the
    // picker does not re-implement that gate.
    providerSelector.addItem("auto", 1);
    providerSelector.addItem("gemini", 2);
    providerSelector.addItem("groq", 3);
    providerSelector.addItem("openrouter", 4);
    providerSelector.addItem("ollama", 5);
    providerSelector.addItem("anthropic", 6);
    providerSelector.setTooltip(
        "LLM provider for the next generation. 'auto' uses whatever the runtime's "
        "environment selects (default: groq). Written to ~/.config/pluginforge/config.json.");
    {
        int startId = 1;
        for (int i = 0; i < providerSelector.getNumItems(); ++i)
            if (providerSelector.getItemText(i).equalsIgnoreCase(activeProvider))
                startId = providerSelector.getItemId(i);
        providerSelector.setSelectedId(startId, juce::dontSendNotification);
    }
    providerSelector.onChange = [this] { writeConfigFromPickers(); };
    addAndMakeVisible(providerSelector);

    modelField.setMultiLine(false);
    modelField.setJustification(juce::Justification::centredLeft);
    modelField.setTextToShowWhenEmpty("model (blank = provider default)", Theme::textSecondary);
    modelField.setText(activeModel, juce::dontSendNotification);
    modelField.setTooltip(
        "Optional model id for the selected provider. Blank uses the provider's "
        "default. Free text, no validation: a bad id fails fast with a provider error.");
    // Commit on Enter or focus-loss, not on every keystroke.
    modelField.onReturnKey  = [this] { writeConfigFromPickers(); };
    modelField.onFocusLost  = [this] { writeConfigFromPickers(); };
    addAndMakeVisible(modelField);

    optionsButton.setTooltip("Plugin type, new or changed patch, provider, model, history and paths.");
    optionsButton.setToggleable(true);
    optionsButton.setColour(juce::TextButton::buttonOnColourId, Theme::surfaceRaised);
    optionsButton.setColour(juce::TextButton::textColourOnId, Theme::textPrimary);
    optionsButton.onClick = [this] { setOptionsOpen(! optionsOpen); };
    addAndMakeVisible(optionsButton);
    setOptionsOpen(false);

    // What a screen reader calls the parts that have no caption.
    promptInput.setTitle("Prompt");
    familySelector.setTitle("Plugin type");
    refineSelector.setTitle("New or changed patch");
    providerSelector.setTitle("Provider");
    modelField.setTitle("Model");

    addAndMakeVisible(statusLabel);
    statusLabel.setText("Ready.", juce::dontSendNotification);
    statusLabel.setJustificationType(juce::Justification::centredLeft);
    // ADR-032 item 7: which runtime the plugin resolved, visible on hover.
    statusLabel.setTooltip(runtimeTooltip());

    // Progress line: hidden until a run starts. Its alpha is pulsed by
    // timerCallback while a subprocess is in flight.
    addChildComponent(progressLabel);
    progressLabel.setJustificationType(juce::Justification::centredLeft);
    progressLabel.setColour(juce::Label::textColourId, Theme::progress);
}

// ── ADR-032 v1 items 2 & 7 ──────────────────────────────────────────────────
void PromptPanel::writeConfigFromPickers()
{
    // "auto" (item id 1) means "not configured" -> empty string, so the request
    // omits `provider` and generate.py's DEFAULT_PROVIDER applies.
    const juce::String provider = providerSelector.getSelectedId() == 1
        ? juce::String()
        : providerSelector.getText().trim();
    const juce::String model = modelField.getText().trim();

    if (provider == activeProvider && model == activeModel)
        return;   // nothing changed (focus-loss fires even on no edit)

    activeProvider = provider;
    activeModel    = model;

    // Load-modify-write: writeTo() only emits non-empty fields, so constructing a
    // fresh PluginConfig here would silently drop an existing generate_script_path
    // / soundfetch_interpreter_path. Preserve them.
    PluginConfig cfg = PluginConfig::load();
    cfg.activeProvider = activeProvider;
    cfg.activeModel    = activeModel;
    cfg.writeTo();   // best-effort; a failed preferences write is not fatal

    // A visible recommendation was planned against the provider/model as they
    // were; an ADR-033 `recommend` response pins those for the generation that
    // follows. Changing the picker now would leave the card showing one provider
    // while the pinned generation used another — same staleness the prompt/family/
    // mode changes above already trigger. (Early-returns above guard the no-op
    // focus-loss case, so this only fires on a real change.)
    if (onRecommendationInvalidated) onRecommendationInvalidated();
}

// ── PF-065: the "Paths…" callout ────────────────────────────────────────────
void PromptPanel::applyRuntimePaths(const juce::String& scriptPath,
                                    const juce::String& pythonPath)
{
    // Same load-modify-write discipline as writeConfigFromPickers(): a fresh
    // PluginConfig would drop active_provider / active_model / the Soundfetch
    // interpreter. An empty field clears that key (writeTo() omits empties).
    PluginConfig cfg = PluginConfig::load();
    cfg.generateScriptPath = scriptPath.trim();
    cfg.pythonPath         = pythonPath.trim();
    cfg.writeTo();

    // Re-resolve so the tooltip and the next generation reflect the new paths
    // without a plugin reload — the picker gives the same immediacy for provider.
    reresolveRuntime();
}

void PromptPanel::reresolveRuntime()
{
    const PluginConfig cfg = PluginConfig::load();
    generateScript = resolveGenerateScript(
        juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory(),
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        cfg,
        &generateScriptSource);
    pythonExe = resolvePythonExe(cfg, &pythonExeSource);
    statusLabel.setTooltip(runtimeTooltip());
}

void PromptPanel::openPathsCallout()
{
    const PluginConfig cfg = PluginConfig::load();

    struct PathsContent : juce::Component, juce::ComponentListener
    {
        juce::Label   scriptLabel { {}, "llm/generate.py" };
        juce::TextEditor scriptField;
        juce::Label   pyLabel { {}, "Python interpreter" };
        juce::TextEditor pyField;
        juce::Label   resolvedLine;
        juce::TextButton saveButton { "Save" };
        juce::String savedScript, savedPy;
        juce::Component::SafePointer<juce::Component> editor;

        // Escape: leave without saving what was typed. Leaving a field saves it, so put the
        // old text back first.
        void cancel()
        {
            scriptField.setText(savedScript, juce::dontSendNotification);
            pyField.setText(savedPy, juce::dontSendNotification);
            if (auto* box = findParentComponentOfClass<juce::CallOutBox>())
            {
                box->setVisible(false);
                box->dismiss();
            }
        }

        PathsContent()
        {
            for (auto* c : { &scriptLabel, &pyLabel, &resolvedLine })
                addAndMakeVisible(c);
            for (auto* e : { &scriptField, &pyField })
            {
                addAndMakeVisible(e);
                e->setMultiLine(false);
                e->onEscapeKey = [this] { cancel(); };
            }
            addAndMakeVisible(saveButton);
            scriptField.setTextToShowWhenEmpty("blank = auto (dev walk / XDG install)",
                                               Theme::textSecondary);
            pyField.setTextToShowWhenEmpty("blank = PLUGINFORGE_PYTHON / python3",
                                           Theme::textSecondary);
            resolvedLine.setColour(juce::Label::textColourId, Theme::textSecondary);
            resolvedLine.setJustificationType(juce::Justification::topLeft);
            setSize(460, 226);   // five lines: a long path can take two
        }

        ~PathsContent() override
        {
            if (editor != nullptr)
                editor->removeComponentListener(this);
        }

        // This window keeps its place, which a smaller editor would cut off.
        void componentMovedOrResized(juce::Component&, bool, bool wasResized) override
        {
            if (wasResized)
                cancel();
        }

        void parentHierarchyChanged() override
        {
            auto* e = findParentComponentOfClass<juce::AudioProcessorEditor>();
            if (e == nullptr)
                return;   // no look to take them from yet
            if (editor == nullptr)
            {
                editor = e;
                e->addComponentListener(this);
            }
            for (auto* field : { &scriptField, &pyField })
            {
                applyThemeFont(*field, Theme::Type::body());
                field->applyColourToAllText(field->findColour(juce::TextEditor::textColourId));
            }
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced(10);
            scriptLabel.setBounds(r.removeFromTop(18));
            scriptField.setBounds(r.removeFromTop(26));
            r.removeFromTop(8);
            pyLabel.setBounds(r.removeFromTop(18));
            pyField.setBounds(r.removeFromTop(26));
            r.removeFromTop(6);
            saveButton.setBounds(r.removeFromBottom(26).removeFromRight(80));
            resolvedLine.setBounds(r);
        }
    };

    auto content = std::make_unique<PathsContent>();
    content->scriptField.setText(cfg.generateScriptPath, juce::dontSendNotification);
    content->pyField.setText(cfg.pythonPath, juce::dontSendNotification);
    content->savedScript = cfg.generateScriptPath;
    content->savedPy     = cfg.pythonPath;
    content->resolvedLine.setText(runtimeTooltip(), juce::dontSendNotification);

    auto* raw = content.get();
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    auto commit = [safeThis, raw]
    {
        if (safeThis != nullptr)
        {
            raw->savedScript = raw->scriptField.getText();
            raw->savedPy     = raw->pyField.getText();
            safeThis->applyRuntimePaths(raw->savedScript, raw->savedPy);
            raw->resolvedLine.setText(safeThis->runtimeTooltip(), juce::dontSendNotification);
        }
    };
    raw->saveButton.onClick = commit;
    raw->scriptField.onReturnKey = commit;
    raw->pyField.onReturnKey = commit;
    // Focus-loss too, so a click straight onto Save (or outside) is not lost.
    raw->scriptField.onFocusLost = commit;
    raw->pyField.onFocusLost = commit;

    // Inside the plugin's window, so it has the plugin's look and closes with it.
    auto* window = findParentComponentOfClass<juce::AudioProcessorEditor>();
    juce::CallOutBox::launchAsynchronously(
        std::move(content),
        window != nullptr ? window->getLocalArea(&pathsButton, pathsButton.getLocalBounds())
                          : pathsButton.getScreenBounds(),
        window);
}

juce::String PromptPanel::runtimeTooltip() const
{
    const juce::String where =
        generateScriptSource == "env"    ? "PLUGINFORGE_LLM_SCRIPT" :
        generateScriptSource == "repo"   ? "repo tree (dev build)" :
        generateScriptSource == "config" ? "~/.config/pluginforge/config.json" :
        generateScriptSource == "xdg"    ? "XDG install (~/.local/share/pluginforge)" :
                                           "not found";
    const juce::String interp =
        pythonExeSource == "env"    ? "PLUGINFORGE_PYTHON" :
        pythonExeSource == "config" ? "~/.config/pluginforge/config.json" :
                                      "python3 (PATH)";
    const juce::String tail = "\ninterpreter: " + interp + " (" + pythonExe + ")";
    if (! generateScript.existsAsFile())
        return "generation runtime: " + where + tail;
    return "generation runtime: " + where + "\n" + generateScript.getFullPathName() + tail;
}

PromptPanel::~PromptPanel()
{
    // ORDER MATTERS. Join the generate worker FIRST (PF-006): it holds a raw
    // reference to the processor and calls loadFaustCode() through it. Until this
    // returns, `this` and every member below are still live for the worker.
    shutdownWorker();

    // juce::Timer stops itself on destruction, but be explicit — this panel is
    // owned by the shell and destroyed on the message thread.
    stopTimer();
}

void PromptPanel::shutdownWorker()
{
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        if (stopping)
            return;                     // idempotent
        stopping = true;
        hasJob   = false;               // drop anything queued but not started
        hasUiFaceJob = false;           // ditto for a pending ui_face job
        hasSecondJob = false;
    }

    // Bump first, so a run that is mid-flight discards its result rather than
    // touching the processor on the way out.
    generation.fetch_add(1, std::memory_order_acq_rel);
    secondStamp.fetch_add(1, std::memory_order_acq_rel);

    // Don't wait out a 180s subprocess cap on plugin teardown — the DAW is
    // closing. SIGKILL makes waitForProcessToFinish return promptly.
    {
        std::lock_guard<std::mutex> lock(childMutex);
        if (activeChild != nullptr)
            activeChild->kill();
    }

    jobCv.notify_all();

    // SUBTLE: this join runs on the message thread, and the worker posts UI
    // updates with MessageManager::callAsync — which QUEUES rather than blocks,
    // so it cannot deadlock against us here. A callSync or a MessageManagerLock
    // on the worker would deadlock; do not add one.
    if (worker.joinable())
        worker.join();
}

// ── Submit / worker thread ──────────────────────────────────────────────────
void PromptPanel::submitPrompt()
{
    // ADR-033: "Plan" (id 4) is the only mode that opts into the recommend
    // review round-trip. New/Add/Redo generate directly, one call.
    if (refineSelector.getSelectedId() == 4)
        queueRequest("recommend");
    else
        queueRequest("generate");
}

void PromptPanel::generateFromRecommendation(const juce::var& plan,
                                             const juce::String& provider,
                                             const juce::String& model)
{
    queueRequest("generate", plan, provider, model);
}

void PromptPanel::retryRecommendation() { queueRequest("recommend"); }
void PromptPanel::generateDirect() { queueRequest("generate"); }

void PromptPanel::updateActionButton()
{
    generateButton.setButtonText(refineSelector.getSelectedId() == 4 ? "Plan" : "Generate");
    updateOptionsLabel();
}

void PromptPanel::queueRequest(const juce::String& action, const juce::var& designPlan,
                               const juce::String& provider, const juce::String& model)
{
    auto text = promptInput.getText().trim();
    if (text.isEmpty())
        return;

    pushHistory(text);

    // PF-021: clear the previous run's error BEFORE starting this one. A good compile
    // clears it too. Before that, nothing ever cleared it on submit — so a prior failure sat on
    // screen through the next generation, including a successful one, and read as
    // the current result. The human reported exactly this on 2026-07-24.
    clearError();

    // Reset the dropped-source and refused-source flags on every submit, message
    // thread, so a prior run's warning never reads as this run's. The worker
    // republishes them on success.
    lastPriorSourceDropped = false;
    lastPriorSourceRefused = false;

    firstPatch = juce::var();   // a new prompt: no second version of the old one

    // Prevent double-submit. Re-enabled once the subprocess returns.
    generateButton.setEnabled(false);
    startWorking();
    statusLabel.setText(action == "recommend" ? "Planning..." : "Generating...",
                        juce::dontSendNotification);

    if (! generateScript.existsAsFile())
    {
        stopWorking();
        setError("generate.py not found. Tried, in order: PLUGINFORGE_LLM_SCRIPT, "
                 "the repo tree above the plugin binary, "
                 "~/.config/pluginforge/config.json (generate_script_path), and "
                 "~/.local/share/pluginforge/llm/generate.py. Set generate_script_path "
                 "in config.json to point at a working runtime.");
        statusLabel.setText("Error: generate.py not found.", juce::dontSendNotification);
        generateButton.setEnabled(true);
        return;
    }

    // PF-006: hand the prompt to the owned worker instead of detaching a thread.
    // A run already in flight is SUPERSEDED — its subprocess is killed and its
    // result discarded — rather than left to race the new one to loadFaustCode().
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        if (stopping)
            return;                     // tearing down: drop the request

        pendingPrompt = text;
        // The load mode and refine mode are read HERE, on the message thread, from
        // the ComboBox, and published with the job. Reading refineSelector on the
        // worker instead would be a data race on a Component, and would also mean a
        // selection made mid-run retroactively changed a generation the user had
        // already started.
        const int refineSel = refineSelector.getSelectedId();
        if (refineSel == 2 || refineSel == 3) { // Add (surgical) or Redo (context)
            pendingMode = PluginForgeProcessor::LoadMode::Iterate;
            pendingPriorSource = processor.currentSource().trim();
        } else { // New (1) or Plan (4) — fresh, no prior source
            pendingMode = PluginForgeProcessor::LoadMode::Fresh;
            pendingPriorSource = juce::String();
        }
        pendingKind = PF_IS_SYNTH != 0 ? "instrument" : "effect";
        pendingFamily = selectedFamilyId();
        pendingRefineMode = refineSel == 2 ? "surgical" : (refineSel == 3 ? "context" : "");
        pendingAction = action;
        pendingDesignPlan = designPlan;
        // Provider/model precedence (ADR-033): an echoed pin from a `recommend`
        // response (`provider`/`model` args, non-empty) overrides the config
        // default; absent a pin, the config's active_provider/active_model
        // (ADR-032 v1) applies. Empty == not configured -> the request omits the
        // key so generate.py's DEFAULT_PROVIDER decides.
        pendingProvider = provider.isNotEmpty() ? provider : activeProvider;
        pendingModel    = model.isNotEmpty()    ? model    : activeModel;
        // Stamp and job published under ONE lock — see the SUBTLE note on
        // `generation` in the header for why re-reading the atomic at pickup was
        // a race that made a run discard itself.
        pendingGeneration = generation.fetch_add(1, std::memory_order_acq_rel) + 1;
        hasJob            = true;
        // ADR-035 §5/A3b: a real job always wins over a merely-pending
        // (not yet started) ui_face job -- see requestUiFace()'s header
        // comment. It would be stale by the time it ran: THIS job is about
        // to produce its own newer compile and its own newer ui_face
        // request anyway.
        hasUiFaceJob      = false;
        hasSecondJob      = false;
        secondStamp.fetch_add(1, std::memory_order_acq_rel);

        if (! worker.joinable())        // started lazily, on first use
            worker = std::thread([this] { workerLoop(); });
    }

    {
        std::lock_guard<std::mutex> lock(childMutex);
        if (activeChild != nullptr)
            activeChild->kill();
    }

    jobCv.notify_one();
}

// ADR-035 §5/A3b. See the header comment for the priority rules against a
// real generate/recommend job. Deliberately does NOT touch statusLabel,
// generateButton, startWorking()/stopWorking(), or clearError() — none of
// PromptPanel's user-facing "a generation is in flight" state, which is the
// whole point of this being invisible when it works and silent when it
// doesn't.
void PromptPanel::requestUiFace(const juce::var& requestBody, const juce::String& key)
{
    if (uiFaceSuppressed)
        return;   // PF-078: env-disabled (the snapshot harness). Same
                  // silent-fallback contract as a missing script below.

    if (! generateScript.existsAsFile())
        return;   // same silent-fallback contract as any other failure path

    {
        std::lock_guard<std::mutex> lock(jobMutex);
        if (stopping)
            return;                     // tearing down: drop the request
        pendingUiFaceBody = requestBody;
        pendingUiFaceKey  = key;
        hasUiFaceJob      = true;

        if (! worker.joinable())        // started lazily, same as queueRequest
            worker = std::thread([this] { workerLoop(); });
    }

    // Deliberately NO activeChild->kill() here. Unlike queueRequest() above,
    // a ui_face request must never preempt whatever is currently running —
    // if that is a real generate/recommend job, it always wins (nothing to
    // do); if it is an OLDER ui_face job, letting it finish naturally
    // (bounded by its own timeout) is simpler than adding a second kill path
    // and costs nothing observable, since only the LATEST pendingUiFaceBody
    // survives to run next regardless.
    jobCv.notify_one();
}

void PromptPanel::patchIsLive(const juce::String& source, int load)
{
    const bool earlier = [&] { std::lock_guard<std::mutex> lock(firstMutex); return load < firstLoad; }();
    const auto body = earlier ? juce::var() : std::exchange(firstPatch, juce::var());
    const bool ask  = body.getProperty("faust_code", {}).toString() == source && source.isNotEmpty();
    // Read now and not when the window opened: turning this off has to work at once.
    if (ask)
        if (const auto second = PluginConfig::load().secondProvider; second.isNotEmpty())
            body.getDynamicObject()->setProperty("second_provider", second);
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        secondStamp.fetch_add(1, std::memory_order_acq_rel);
        hasSecondJob = ask && ! stopping;
        pendingSecondBody = hasSecondJob ? body : juce::var();
    }
    // The worker exists: it wrote the patch. A second version already being written
    // sees the new stamp and stops.
    jobCv.notify_one();
}

void PromptPanel::submitPromptForTest(const juce::String& text)
{
    promptInput.setText(text, juce::dontSendNotification);
    // Preserve the established test seam's meaning: drive the generation path.
    // The new recommendation action has its own explicit seam below.
    queueRequest("generate");
}

void PromptPanel::requestRecommendationForTest(const juce::String& text)
{
    promptInput.setText(text, juce::dontSendNotification);
    queueRequest("recommend");
}

void PromptPanel::clickGenerateButtonForTest(const juce::String& text)
{
    promptInput.setText(text, juce::dontSendNotification);
    submitPrompt();   // the real routing decision — do not shortcut to queueRequest
}

juce::String PromptPanel::selectedFamilyId() const
{
    if (familySelector.getSelectedId() == 1)
        return "auto";

    const int id = familySelector.getSelectedId();
    if (PF_IS_SYNTH != 0)
    {
        if (id == 3) return "drum_synth";
        if (id == 4) return "generator";
        return "synth";
    }
    return id == 3 ? "granular_effect" : "effect";
}

juce::String PromptPanel::familyForTest() const
{
    if (selectedFamilyId() != "auto")
        return selectedFamilyId();
    return GenerationProfiles::resolveAuto(promptInput.getText(), PF_IS_SYNTH != 0).id;
}

void PromptPanel::setFamilyForTest(const juce::String& family)
{
    if (family.equalsIgnoreCase("auto")) { familySelector.setSelectedId(1); return; }
    if (PF_IS_SYNTH != 0)
    {
        if (family == "drum_synth") familySelector.setSelectedId(3);
        else if (family == "generator") familySelector.setSelectedId(4);
        else if (family == "synth") familySelector.setSelectedId(2);
    }
    else
    {
        if (family == "granular_effect") familySelector.setSelectedId(3);
        else if (family == "effect") familySelector.setSelectedId(2);
    }
}

void PromptPanel::updateAutoFamilyLabel()
{
    const auto& autoResolved = GenerationProfiles::resolveAuto(promptInput.getText(), PF_IS_SYNTH != 0);

    // Real bug, found 2026-08-25 while adding the hint below, confirmed against
    // a genuine X11 window (not just this headless test target's own gap):
    // ComboBox::getSelectedId() (juce_ComboBox.cpp:250-256) does not trust its
    // own currentId -- it returns 0 unless the LABEL's currently displayed text
    // still equals the stored item's text. ComboBox::changeItemText() rewrites
    // the stored item text but never the label, so the very next line used to
    // desync them the first time this function ever ran, silently turning
    // every "Auto" selection into "nothing selected" (-> selectedFamilyId()'s
    // fallback, "effect"/"synth") from the SECOND keystroke onward -- Auto's
    // whole point (routing drum/granular/generator prompts) stopped working
    // for any user who left it selected and typed. wasAuto is read BEFORE
    // changeItemText so it reflects real state, not the about-to-be-corrupted
    // one; the setText() call below re-finds item 1 by its NEW text (already
    // equal, since changeItemText just set it) and goes through
    // setSelectedId() internally, which is what actually keeps currentId and
    // the label in agreement.
    const bool wasAuto = familySelector.getSelectedId() == 1;
    const auto newAutoItemText = "Auto -> " + juce::String(autoResolved.displayName);
    familySelector.changeItemText(1, newAutoItemText);
    if (wasAuto)
        familySelector.setText(newAutoItemText, juce::dontSendNotification);

    // Deterministic prompt-writing hint, riding this same keystroke-triggered
    // slot rather than a new round trip -- no model call, no prompt/generation
    // budget spent. Uses the family that will ACTUALLY be used: resolveAuto()'s
    // guess when "Auto" is selected, but the explicitly-picked family
    // otherwise, so the hint stays correct even when the user overrides Auto.
    // A future LLM-backed expander can sit behind its own gate later; this is
    // the deterministic vocabulary already sitting in
    // llm/generation_profiles.json's prompt_brief, unused until now.
    const auto* activeProfile = selectedFamilyId() == "auto"
                                     ? &autoResolved
                                     : GenerationProfiles::find(selectedFamilyId());
    currentFamilyHint = activeProfile != nullptr
                             ? juce::String(activeProfile->promptBrief)
                             : "Generation family. Auto resolves deterministically from the prompt.";
    familySelector.setTooltip(currentFamilyHint);
    updateOptionsLabel();
}

// ── Generation worker ───────────────────────────────────────────────────────
void PromptPanel::workerLoop()
{
    for (;;)
    {
        juce::String prompt;
        juce::uint64 myGeneration = 0;
        auto mode = PluginForgeProcessor::LoadMode::Fresh;
        juce::String priorSource;
        juce::String kind;
        juce::String family;
        juce::String refineMode, action, provider, model;
        juce::var designPlan;
        juce::var uiFaceBody, secondBody;
        juce::String uiFaceKey;
        juce::uint64 stamp = 0;
        bool runReal = false, runSecond = false;
        {
            std::unique_lock<std::mutex> lock(jobMutex);
            // ADR-035 §5/A3b: a ui_face job alone is also enough to wake this
            // loop, but a real job (checked first below) always takes
            // priority — see requestUiFace()'s header comment.
            jobCv.wait(lock, [this] { return hasJob || hasUiFaceJob || hasSecondJob || stopping; });
            if (stopping)
                return;

            if (hasJob)
            {
                prompt       = pendingPrompt;
                myGeneration = pendingGeneration;
                mode         = pendingMode;
                priorSource  = pendingPriorSource;
                kind         = pendingKind;
                family       = pendingFamily;
                refineMode   = pendingRefineMode;
                action       = pendingAction;
                designPlan   = pendingDesignPlan;
                provider     = pendingProvider;
                model        = pendingModel;
                hasJob       = false;
                runReal      = true;
            }
            else if (hasUiFaceJob)
            {
                uiFaceBody   = pendingUiFaceBody;
                uiFaceKey    = pendingUiFaceKey;
                hasUiFaceJob = false;
            }
            else
            {
                secondBody   = pendingSecondBody;
                stamp        = secondStamp.load(std::memory_order_acquire);
                hasSecondJob = false;
                runSecond    = true;
            }
        }

        if (runReal)
            runGeneration(prompt, myGeneration, mode, priorSource, kind, family,
                          refineMode, action, designPlan, provider, model);
        else if (runSecond)
            runSecondVersion(secondBody, stamp);
        else
            runUiFace(uiFaceBody, uiFaceKey);
    }
}

// ADR-035 §5/A3b. Same subprocess mechanics as runGeneration below —
// request-file encoding, register-before-start, bounded wait+kill, "last
// line starting with {" extraction — deliberately kept on THIS worker
// instead of a second independent thread: a second thread calling
// juce::ChildProcess::start() concurrently with this one wedged EditorSessionTest
// under `check.sh full`'s ASAN/UBSAN build (JUCE Assertion failures in
// juce_TemporaryFile.cpp and juce_Component.cpp, then a hang) — reproduced,
// then confirmed gone by routing here instead, where this worker is now the
// ONLY thread in the process that ever forks a subprocess, full stop.
//
// No staleness stamp (contrast runGeneration's `generation`/stale()): this
// worker runs at most one job at a time, so by the time ANY ui_face job is
// picked up here, a newer one is either what got coalesced into
// pendingUiFaceBody (nothing to invalidate — it hasn't run yet) or is still
// queued behind it. The one case that matters — a real generate/recommend
// job preempting a RUNNING ui_face subprocess — is handled by
// queueRequest()'s existing unconditional activeChild->kill(), which this
// function's own bounded wait already treats as an ordinary early return
// (empty/partial output -> onUiFaceResult delivers a harmless non-object
// var, same as any other failure).
void PromptPanel::runUiFace(const juce::var& requestBody, const juce::String& key)
{
    // One bounded LLM call (llm/ui_face.py: max_tokens=1100, no compile-retry loop), so
    // a shorter wait than a generation's.
    static constexpr int kUiFaceTimeoutMs = 45 * 1000;
    const auto result = runQuietly(requestBody, kUiFaceTimeoutMs, [this]
    {
        std::lock_guard<std::mutex> lock(jobMutex);
        return hasJob || stopping;
    });

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, key, result]
    {
        if (safeThis != nullptr && safeThis->onUiFaceResult)
            safeThis->onUiFaceResult(key, result);
    });
}

void PromptPanel::runSecondVersion(const juce::var& requestBody, juce::uint64 stamp)
{
    static constexpr int kSecondVersionTimeoutMs = 300 * 1000;   // llm/CONTRACT.md
    const auto cancelled = [this, stamp]
    { return secondStamp.load(std::memory_order_acquire) != stamp; };
    const auto result = runQuietly(requestBody, kSecondVersionTimeoutMs, cancelled);

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, requestBody, result, stamp]
    {
        // Checked here as well: a submit can land while this message is queued.
        if (safeThis != nullptr && safeThis->onSecondVersion
            && safeThis->secondStamp.load(std::memory_order_acquire) == stamp)
            safeThis->onSecondVersion(requestBody, result);
    });
}

juce::var PromptPanel::runQuietly(const juce::var& requestBody, int timeoutMs,
                                  const std::function<bool()>& unwanted)
{
    // A4-style request file (see runGeneration below): one JSON escaping
    // layer via juce::JSON::toString, not a hand-assembled payload — the
    // params array can contain arbitrary Faust label text.
    juce::TemporaryFile requestFile(".json");
    // Forced "\n" — juce_File.h:781-784's replaceWithText defaults to
    // "\r\n"; every write in this codebase avoids it (PromptPanelThreadingTest
    // paid for this trap once, host/tests/FakeGenerator.h's header comment).
    const bool wroteRequest = requestFile.getFile().replaceWithText(
        juce::JSON::toString(requestBody, /* allOnOneLine */ true), false, false, "\n");

    if (! wroteRequest)
        return {};

    Subprocess child;

    // Same RAII shape as runGeneration's ChildRegistration below — a stale
    // activeChild pointer would be a use-after-free of its own once `child`
    // leaves scope.
    struct ChildRegistration
    {
        PromptPanel& panel;
        ~ChildRegistration()
        {
            std::lock_guard<std::mutex> lock(panel.childMutex);
            panel.activeChild = nullptr;
        }
    } registration { *this };

    {
        std::lock_guard<std::mutex> lock(childMutex);
        activeChild = &child;
    }

    // FOUND THE HARD WAY (a real, reproduced bug, not a hypothetical): a real
    // generate/recommend job that arrives WHILE this function is still
    // between "picked up by workerLoop" and "activeChild registered above"
    // is invisible to queueRequest()'s activeChild->kill() -- killing a
    // null activeChild does nothing.
    // Without this check, the ui_face subprocess starts anyway and the real
    // job sits behind it for as long as this one takes to finish -- caught by EditorSessionTest scenario 9's 30s-sleep
    // teardown probe timing out at ~30s instead of returning promptly.
    // runGeneration below closes the exact same window the exact same way:
    // register activeChild FIRST (so a kill reaching it once it registers
    // can still succeed), THEN check "am I still wanted" before start().
    // hasJob is the read that matters (a real job always wins -- see
    // requestUiFace()'s header comment); `stopping` covers teardown.
    if (unwanted())
        return {};

    const auto pythonExeCopy = this->pythonExe;
    juce::StringArray argv { pythonExeCopy, generateScript.getFullPathName(),
                             "--request-file", requestFile.getFile().getFullPathName() };

    const bool started = child.start(
        argv, Subprocess::wantStdOut | Subprocess::wantStdErr);

    if (! started)
        return {};

    // Bounded wait, kill on expiry. In short steps, because a kill() that lands between
    // the check above and start() reaches nothing, and this wait can be minutes long.
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMs;
    while (! child.waitForProcessToFinish(100))
    {
        if (unwanted() || juce::Time::getMillisecondCounterHiRes() >= deadline)
        {
            child.kill();
            return {};
        }
    }

    // FOUND THE HARD WAY, same investigation as the pre-start() check above:
    // a real job's queueRequest() may have killed THIS child while we were
    // waiting — waitForProcessToFinish() then returns true (a killed process
    // is not running) and this looks like an ordinary fast exit. But
    // Subprocess::kill() is SIGKILL to the direct child ONLY; it does not reach a
    // grandchild the direct child had not yet reaped — e.g. `/bin/sh`
    // running `sleep 30; cat …` forks `sleep` as a separate process, and
    // killing `/bin/sh` orphans it. The orphan keeps its inherited copy of
    // the pipe's write end open for however long IT still has left, so
    // readAllProcessOutput() below would block on it regardless of the
    // direct child already being dead. runGeneration below hits this exact
    // shape (EditorSessionTest scenario 9's 30s-sleep teardown probe) and
    // avoids it with the identical check, in the identical place, for the
    // identical reason — confirmed by reproducing scenario 9's ~30s teardown
    // stall with this check absent, and a clean, prompt teardown with it
    // present (full EditorSessionTest run: 428/0 in ~60s, down from
    // 4-5 minutes with recurring stalls before this and the pre-start()
    // check above both existed).
    if (unwanted())
        return {};

    const auto raw = child.readAllProcessOutput();

    juce::String jsonLine;
    for (auto& line : juce::StringArray::fromLines(raw))
    {
        auto trimmed = line.trim();
        if (trimmed.startsWith("{"))
            jsonLine = trimmed;
    }

    if (jsonLine.isEmpty())
        return {};

    return juce::JSON::parse(jsonLine);
}

void PromptPanel::runGeneration(const juce::String& promptText, juce::uint64 myGeneration,
                                PluginForgeProcessor::LoadMode mode,
                                const juce::String& priorSource,
                                const juce::String& kind,
                                const juce::String& family,
                                const juce::String& refineMode,
                                const juce::String& action,
                                const juce::var& designPlan,
                                const juce::String& provider,
                                const juce::String& model)
{
    // Superseded, or shutting down: nothing this run produces is wanted any more.
    // Checked before touching the processor and again before publishing.
    auto stale = [this, myGeneration]
    {
        return generation.load(std::memory_order_acquire) != myGeneration;
    };

    // SUBTLE: SafePointer's underlying WeakReference is NOT atomic on the pointer
    // it guards (verified against juce_WeakReference.h: SharedPointer::owner is a
    // plain pointer, written by clearPointer() / read by get() with no atomic or
    // mutex — only the wrapper's ref-count is atomic). This capture is safe only
    // because safeThis is ever dereferenced (== nullptr, ->) inside callAsync
    // lambdas below, which run on the message thread — the same thread that runs
    // the panel's destructor (clearPointer()). The worker itself only copies
    // safeThis (ref-count-atomic-safe); it never dereferences it.
    //
    // Still required even though the worker is now joined: a callAsync posted
    // just before the join runs AFTER ~PromptPanel returns.
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    auto scriptPath = generateScript.getFullPathName();

    // Interpreter resolved once in the constructor (resolvePythonExe): env
    // PLUGINFORGE_PYTHON → config.json python_path → "python3". Copied here so
    // the worker thread never re-reads the environment.
    const auto pythonExe = this->pythonExe;

    // Sound because this worker is owned and joined by ~PromptPanel, and
    // juce_AudioProcessor.cpp:51-57 asserts the editor (hence this panel) is
    // destroyed before the processor. The DETACHED thread this replaced could
    // outlive both, which is what made the same expression a use-after-free.
    auto& proc = processor;

    const auto prompt = promptText.toStdString();

    {
        // A4: declared BEFORE `child` so it outlives every exit path through this
        // function — every branch below is a plain `return`, nothing skips a
        // destructor, and ~TemporaryFile deletes the file it wrote
        // (juce_TemporaryFile.h:116-122). std::optional rather than a
        // default-constructed TemporaryFile because it is only needed when
        // there is a prior source to send; the file itself isn't created until
        // written to either way (juce_TemporaryFile.h:78-83).
        std::optional<juce::TemporaryFile> requestFile;
        Subprocess child;

        // Register for the lifetime of `child` so submit/teardown can kill it.
        // Deregistered by the RAII guard below BEFORE `child` leaves scope —
        // a stale activeChild pointer would be a use-after-free of its own.
        struct ChildRegistration
        {
            PromptPanel& panel;
            ~ChildRegistration()
            {
                std::lock_guard<std::mutex> lock(panel.childMutex);
                panel.activeChild = nullptr;
            }
        } childRegistration { *this };

        {
            std::lock_guard<std::mutex> lock(childMutex);
            activeChild = &child;
        }

        // Registering BEFORE start() is deliberate and safe: Subprocess::kill()
        // on a not-yet-started child is a no-op returning true. Registering after start() would leave a window in
        // which a supersede or a teardown could not reach the process.
        //
        // If a supersede/shutdown already fired, don't even start the subprocess.
        if (stale())
            return;

        // A4: refine carries the prior Faust source via a request file, not argv
        // — juce::JSON::toString gives one clean escaping layer for source that
        // can contain quotes, newlines, anything (see host/tests/FakeGenerator.h's
        // note on why a hand-assembled payload isn't safe here).
        juce::StringArray argv { pythonExe, scriptPath };
        bool usedRequestFile = false;

        // Use --request-file whenever structured fields are needed (prior_source,
        // kind, refine_mode). generate.py:331 already consumes `kind` from the
        // request; this wires it to the UI. The old --prompt path (argv fallback)
        // cannot carry structured fields, so it is now reserved for the trivial
        // case: no kind override AND no prior source AND no refine_mode override.
        // refineMode is the job snapshot (submitPrompt), not a worker-thread read
        // of refineSelector — reading the ComboBox here would be a data race.
        const bool needsRequestFile = action == "recommend" || designPlan.isObject()
                                   || priorSource.isNotEmpty() || kind.isNotEmpty()
                                   || refineMode.isNotEmpty()
                                   || provider.isNotEmpty() || model.isNotEmpty();
        juce::var request;
        if (needsRequestFile)
        {
            requestFile.emplace(".json");
            auto* obj = new juce::DynamicObject();
            request = juce::var(obj);
            obj->setProperty("prompt", promptText);
            obj->setProperty("action", action);
            obj->setProperty("prior_source", priorSource);
            obj->setProperty("kind", kind);
            obj->setProperty("family", family);
            obj->setProperty("refine_mode", refineMode);
            if (designPlan.isObject()) obj->setProperty("design_plan", designPlan);
            // ADR-032 v1 / ADR-033: provider/model are OPTIONAL. Omitted when
            // empty — an explicit "" would defeat generate.py's
            // request.get("provider", DEFAULT_PROVIDER) fallback (the key would
            // exist, so the default never applies). The value here already
            // reflects ADR-033 precedence (echoed pin > config default), set in
            // submitPrompt().
            if (provider.isNotEmpty()) obj->setProperty("provider", provider);
            if (model.isNotEmpty())    obj->setProperty("model", model);
            // Forced "\n": juce_File.h:781-784's replaceWithText defaults
            // lineEndings to "\r\n", a trap host/tests/FakeGenerator.h already
            // paid for once (PromptPanelThreadingTest). generate.py's json.loads
            // doesn't care about a stray CR the way a POSIX shell does, but every
            // other write in this codebase already avoids it, for no reason to
            // be the one exception.
            usedRequestFile = requestFile->getFile().replaceWithText(
                juce::JSON::toString(request, /* allOnOneLine */ true),
                false, false, "\n");
        }

        if (usedRequestFile)
        {
            argv.add("--request-file");
            argv.add(requestFile->getFile().getFullPathName());
        }
        else
        {
            // Degrades the PAYLOAD only, never pendingMode (captured at submit,
            // see submitPrompt) — a first generation with Refine ticked (nothing
            // to refine yet) or a temp-file write failure both fall back to a
            // plain, from-scratch request rather than sending an empty or
            // half-written prior_source.
            argv.add("--prompt");
            argv.add(promptText);
        }

        // execvp with an argv array — no shell interpretation of the prompt text.
        bool started = child.start(
            argv, Subprocess::wantStdOut | Subprocess::wantStdErr);

        if (! started)
        {
            juce::MessageManager::callAsync([safeThis, pythonExe]
            {
                if (safeThis == nullptr) return;
                safeThis->stopWorking();
                safeThis->setError("Failed to start interpreter: " + pythonExe);
                safeThis->statusLabel.setText("Error: failed to start " + pythonExe + ".",
                                              juce::dontSendNotification);
                safeThis->generateButton.setEnabled(true);
            });
            return;
        }

        // Bound the wait before reading: readAllProcessOutput() alone blocks until
        // EOF, so a hung generate.py (network stall, interactive pdb, ...) would
        // wedge this thread forever with the button stuck disabled. Wait with a
        // cap, kill on expiry. SUBTLE: the child could in principle fill the 64KB
        // pipe buffer and block writing before exiting — but the payload is one
        // JSON line (small), and even then this degrades to a bounded timeout+kill,
        // never an unbounded hang.
        if (! child.waitForProcessToFinish(kSubprocessTimeoutMs))
        {
            child.kill();

            // A supersede or a teardown is the OTHER reason this wait ends early —
            // both kill the child, which makes waitForProcessToFinish return. That
            // is not a timeout and must not be reported as one.
            if (stale())
                return;

            juce::MessageManager::callAsync([safeThis]
            {
                if (safeThis == nullptr) return;
                safeThis->stopWorking();
                safeThis->setError(
                    "The generator did not exit within "
                    + juce::String(kSubprocessTimeoutMs / 1000) + "s and was killed.\n\n"
                    "This is the backstop, not the normal timeout path — generate.py "
                    "budgets itself to finish well inside this window and report why. "
                    "Reaching here means the interpreter itself is wedged: check that "
                    "PLUGINFORGE_PYTHON points at a working python3, and that "
                    "llm/generate.py is not waiting on stdin.");
                safeThis->statusLabel.setText("Error: generator wedged (killed at "
                                              + juce::String(kSubprocessTimeoutMs / 1000)
                                              + "s).", juce::dontSendNotification);
                safeThis->generateButton.setEnabled(true);
            });
            return;
        }

        const int exitCode = child.getExitCode();

        // SUBTLE: a killed child makes waitForProcessToFinish return TRUE, not
        // false — it polls isRunning(), and a SIGKILLed process is not running.
        // So the supersede/teardown path arrives HERE, on the success branch,
        // with a truncated or empty pipe. Without this check that would surface
        // as "generator produced no result", i.e. a superseded run would report a
        // spurious error over the top of the run that replaced it.
        if (stale())
            return;

        // Verified: readAllProcessOutput() blocks until EOF; stdout and stderr are
        // merged into one pipe on Linux when both want flags are set. The process
        // has exited by here, so this returns promptly. generate.py's --prompt path
        // (generate_json()) is confirmed silent on stdout, so the only way stray
        // text mixes in is a startup crash (e.g. missing ANTHROPIC_API_KEY)
        // dumping a traceback — handled below by the "no JSON in output" branch.
        auto raw = child.readAllProcessOutput();

        // generate.py --prompt outputs exactly one JSON line to stdout.
        // Find the last line that starts with '{' in case stderr text is mixed in.
        juce::String jsonLine;
        for (auto& line : juce::StringArray::fromLines(raw))
        {
            auto trimmed = line.trim();
            if (trimmed.startsWith("{"))
                jsonLine = trimmed;
        }

        if (jsonLine.isEmpty())
        {
            // The child says 255 when it can't run the program at all (Subprocess::start).
            const auto status = exitCode == 255 && raw.isEmpty()
                ? "Can't run " + pythonExe + ". Install Python 3.11 or newer, then run install.sh again."
                : raw.contains("ModuleNotFoundError")
                    ? juce::String("Python is missing packages that generation needs. Run install.sh again.")
                    : "Error: generator produced no result (exit " + juce::String(exitCode) + ").";
            juce::MessageManager::callAsync([safeThis, raw, exitCode, status]
            {
                if (safeThis == nullptr) return;
                safeThis->stopWorking();
                safeThis->setError("No JSON in generator output (exit code " + juce::String(exitCode) + ") — full output:\n\n" + raw);
                safeThis->statusLabel.setText(status,
                                              juce::dontSendNotification);
                safeThis->generateButton.setEnabled(true);
            });
            return;
        }

        // Verified against juce_JSON.h / juce_Variant.h: JSON::parse(const String&)
        // returns a var; getProperty(Identifier, default) gives typed access.
        auto parsed = juce::JSON::parse(jsonLine);

        if (! parsed.isObject())
        {
            juce::MessageManager::callAsync([safeThis, raw, exitCode]
            {
                if (safeThis == nullptr) return;
                safeThis->stopWorking();
                safeThis->setError("Malformed JSON object from generator (exit code " + juce::String(exitCode) + ") — raw output:\n\n" + raw);
                safeThis->statusLabel.setText("Error: malformed generator payload.",
                                              juce::dontSendNotification);
                safeThis->generateButton.setEnabled(true);
            });
            return;
        }

        bool success = parsed.getProperty("success", false);
        auto faustCode = parsed.getProperty("faust_code", juce::String()).toString();
        auto errorMsg  = parsed.getProperty("error", juce::String()).toString();
        // ADR-011 `reason` (added with PF-019): ok | invalid_faust | timeout |
        // rate_limited | no_credentials | error. Absent on responses from an older
        // generate.py, which is why the default is empty and statusForReason()
        // falls back to the generic text rather than asserting.
        auto reason = parsed.getProperty("reason", juce::String()).toString();
        // The setup is at fault, and this is the one thing to do (llm/setup_check.py).
        const auto fix = parsed.getProperty("fix", {}).toString();
        // Additive (2026-08-13): present only when reason == "rate_limited",
        // per generate.py's _failure(). 0.0 on any older generate.py or any
        // other reason -- statusForReason() falls back to generic wording.
        const double retryAfterSeconds = parsed.getProperty("retry_after", 0.0);
        auto resolvedFamily = parsed.getProperty("family", family).toString();
        auto familySource = parsed.getProperty("family_source", "explicit").toString();
        // generate.py:381-386: the user asked to carry the prior source (Refine on)
        // but the request overflowed the token budget, so this is a plain regen
        // from scratch. The shell surfaces it as a warning on the status line; the
        // user deserves to know "refine" silently became "start over". Absent on
        // older generate.py — default false, no warning.
        const bool priorSourceDropped = parsed.getProperty("prior_source_dropped", false);

        // generate.py surgical (Add) mode hard-fail (llm/generate.py's
        // _prior_source_refused_response): the prior source was too large for
        // the token budget, and — unlike priorSourceDropped's soft degrade in
        // "Redo"/legacy mode — Add mode refuses rather than silently regenerate
        // from scratch, because that would break the "minimal, surgical change"
        // contract the user picked Add for. It is a HARD ERROR: `success` is
        // false, `reason` is "error" (the ADR-011 enum stays closed; this flag is
        // the discriminator, not a new reason value), so this belongs in the
        // `! success` branch below, not the success path above.
        const bool priorSourceRefused = parsed.getProperty("prior_source_refused", false);

        if (action == "recommend")
        {
            auto recommendation = parsed.getProperty("recommendation", {});
            auto resolvedProvider = parsed.getProperty("provider", {}).toString();
            auto resolvedModel = parsed.getProperty("model", {}).toString();
            const bool targetMismatch = reason == "target_mismatch";
            juce::MessageManager::callAsync(
                [safeThis, success, recommendation, resolvedProvider, resolvedModel,
                 errorMsg, targetMismatch, fix]
                {
                    if (safeThis == nullptr) return;
                    safeThis->stopWorking();
                    safeThis->generateButton.setEnabled(true);
                    if (success && recommendation.isObject())
                    {
                        safeThis->statusLabel.setText("Recommendation ready - review below.",
                                                      juce::dontSendNotification);
                        if (safeThis->onRecommendationReady)
                            safeThis->onRecommendationReady(recommendation, resolvedProvider,
                                                            resolvedModel);
                    }
                    else
                    {
                        const auto message = errorMsg.isNotEmpty()
                                                 ? errorMsg
                                                 : juce::String("Recommendation failed with no error text.");
                        safeThis->setError(message);
                        safeThis->statusLabel.setText(targetMismatch
                                                          ? "Wrong Incant Audio target."
                                                          : fix.isNotEmpty() ? fix : juce::String("Recommendation failed."),
                                                      juce::dontSendNotification);
                        if (safeThis->onRecommendationFailure)
                            safeThis->onRecommendationFailure(message, ! targetMismatch,
                                                              targetMismatch);
                    }
                });
            return;
        }

        if (! success || faustCode.isEmpty())
        {
            juce::MessageManager::callAsync([safeThis, errorMsg, reason, exitCode, priorSourceRefused, retryAfterSeconds, fix]
            {
                if (safeThis == nullptr) return;
                safeThis->stopWorking();
                juce::String fullErr = errorMsg.isNotEmpty()
                                           ? errorMsg
                                           : juce::String("Generation failed with no error text.");
                if (exitCode != 0)
                    fullErr += "\n\n(Process exited with status code " + juce::String(exitCode) + ")";
                safeThis->setError(fullErr);
                // lastPriorSourceRefused is a message-thread member, same
                // discipline as lastPriorSourceDropped below: written here, read
                // by the shell on the same thread (priorSourceRefusedForTest()).
                safeThis->lastPriorSourceRefused = priorSourceRefused;
                // statusForReason(reason) would say "LLM error (see errors
                // below)" here -- true (reason IS "error") but useless: a
                // refusal has one specific, actionable fix, and
                // statusForReason's own header comment promises "what to DO,
                // not just what happened". reason stays "error" deliberately
                // (see the flag's declaration above), so the discriminator has
                // to be the flag, not a new reason branch inside
                // statusForReason -- that function's whole contract is reading
                // `reason` alone.
                // ASCII only -- juce::String(const char*) asserts on any byte
                // above 127 (juce_String.cpp:315; see this file's promptInput
                // setup for where that bit the project once already). Plain
                // hyphen, not an em dash.
                safeThis->statusLabel.setText(
                    priorSourceRefused
                        ? "Prior patch too large for Add - choose Redo, or simplify the patch."
                        : fix.isNotEmpty() ? fix : statusForReason(reason, retryAfterSeconds),
                    juce::dontSendNotification);
                safeThis->generateButton.setEnabled(true);
                // No target_mismatch handling here: ADR-033 condition 2 scoped
                // detect_target_mismatch to the `recommend` action only, so the
                // legacy `generate` path this branch serves never sees that
                // reason. The recommend path returns earlier (action == "recommend").
            });
            return;
        }

        // THE check PF-006 exists for. Last gate before touching the processor:
        // if this run has been superseded, or the panel is tearing down, do not
        // publish. A superseded run reaching here would race the run that
        // replaced it into loadFaustCode() and could install the OLDER patch.
        if (stale())
            return;

        // proc outlives this worker: the worker is joined by ~PromptPanel, and
        // juce_AudioProcessor.cpp:51-57 asserts the editor is destroyed before the
        // processor. loadFaustCode() posts the actual JIT compile to FaustEngine's
        // own background thread and returns immediately — it does not block or
        // touch the audio thread. Pass the originating prompt (FLEET req #4) so a
        // DAW-saved session persists what was asked for, not just the code.
        // `mode` is the one captured at submit (see submitPrompt), not a fresh
        // read of the toggle.

        // Posted before the compile starts. After it, a quick compile could report first, and
        // this would then overwrite "DSP live" and arrive too late with the warnings.
        //
        // UI components must only be touched on the message thread. lastPriorSourceDropped
        // is also a message-thread member: it is written HERE, inside the callAsync, and
        // read by the shell on the same thread (priorSourceDroppedForTest()).
        juce::MessageManager::callAsync([safeThis, faustCode, priorSourceDropped, parsed]
        {
            if (safeThis == nullptr) return;
            // generateButton re-enables here, when the subprocess returns; the JIT
            // compile is still running on FaustEngine's compile thread. True ready
            // status arrives via onFaustCompileSuccess, routed to setStatus() by the
            // shell. The progress animation belongs to the subprocess phase, so it
            // stops now even though the JIT swap has not landed yet.
            safeThis->stopWorking();
            safeThis->generateButton.setEnabled(true);
            safeThis->lastPriorSourceDropped = priorSourceDropped;
            safeThis->noteKnobCheck(parsed);
            safeThis->statusLabel.setText("JIT compiling: " +
                faustCode.substring(0, 40) + "...", juce::dontSendNotification);
        });

        // A new patch can have a second version, so its request is kept, with what the
        // answer added. Add and Redo change a patch the user already has: those get none.
        // Posted first, so it is there before the compile reports back.
        // Under the lock from here, so that by then the number of the load is there too.
        std::unique_lock<std::mutex> first(firstMutex);
        const auto author = parsed.getProperty("provider", {}).toString();
        if (mode == PluginForgeProcessor::LoadMode::Fresh && author.isNotEmpty() && request.isObject())
        {
            auto* body = request.getDynamicObject();
            body->setProperty("action", "alternate");
            body->setProperty("faust_code", faustCode);
            body->setProperty("provider", author);
            body->setProperty("model", parsed.getProperty("model", {}).toString());
            juce::MessageManager::callAsync([safeThis, request, myGeneration]
            {
                if (safeThis == nullptr
                    || safeThis->generation.load(std::memory_order_acquire) != myGeneration)
                    return;
                safeThis->firstPatch = request;
            });
        }

        firstLoad = proc.loadFaustCode(faustCode, juce::String(prompt), mode,
                                       resolvedFamily, familySource);
        first.unlock();
    }   // `child` (and its registration) go out of scope here
}

// ── Status / error surfaces ─────────────────────────────────────────────────
void PromptPanel::noteKnobCheck(const juce::var& response)
{
    const auto check = response.getProperty("knob_check", {});
    const auto* why  = check.getProperty("why", {}).getArray();
    const auto source = response.getProperty("faust_code", {}).toString();
    knobWarnings.erase(source);   // the last word on a patch is the one that counts
    if (check.getProperty("status", {}).toString() != "unsafe" || why == nullptr || why->isEmpty())
        return;
    if (knobWarnings.size() > 50)   // nobody goes back that far
        knobWarnings.clear();
    knobWarnings[source] = why->getFirst().toString();
}

juce::String PromptPanel::knobWarning(const juce::String& source) const
{
    const auto found = knobWarnings.find(source);
    return found != knobWarnings.end() ? found->second : juce::String();
}

void PromptPanel::setStatus(const juce::String& text)
{
    statusLabel.setText(text, juce::dontSendNotification);
}

void PromptPanel::setError(const juce::String& fullText)
{
    errorText = fullText;
    if (onErrorChanged)
        onErrorChanged();
}

void PromptPanel::clearError()
{
    setError({});
}

void PromptPanel::setRefineModesAvailable(bool available)
{
    refineSelector.setItemEnabled(2, available);
    refineSelector.setItemEnabled(3, available);
    // The closed box must never keep DISPLAYING a mode the dropdown no longer
    // offers — force back to New. Only matters if the source that made Add/Redo
    // available disappears out from under an open editor (e.g. a source-less
    // blob restored into a live session) — not a path either call site above
    // actually drives today, but cheap enough to make correct rather than
    // merely likely-fine.
    if (! available && refineSelector.getSelectedId() != 1)
    {
        refineSelector.setSelectedId(1, juce::dontSendNotification);
        updateActionButton();
    }
}

// ── Progress animation ──────────────────────────────────────────────────────
void PromptPanel::startWorking()
{
    isWorking   = true;
    workStartMs = juce::Time::currentTimeMillis();
    pulsePhase  = 0.0f;
    progressLabel.setVisible(true);
    startTimerHz(30);   // pulse the "Working…" label

    // Lock the "Paths…" affordance for the duration of a run. reresolveRuntime()
    // reassigns generateScript / pythonExe on the message thread; runGeneration()
    // reads both on the worker thread at pickup. They used to be immutable after
    // construction, so the worker read was race-free by construction -- the
    // callout is the only thing that can now mutate them, so gating it here keeps
    // that guarantee, and also stops a mid-run path change from silently applying
    // to a generation the user already started (same reasoning as the job-field
    // snapshot in submitPrompt()).
    pathsButton.setEnabled(false);
}

void PromptPanel::stopWorking()
{
    isWorking = false;
    stopTimer();
    progressLabel.setVisible(false);
    progressLabel.setAlpha(1.0f);
    pathsButton.setEnabled(true);
}

void PromptPanel::timerCallback()
{
    if (! isWorking)
    {
        stopTimer();
        return;
    }

    // Indeterminate pulse: the one-shot subprocess (ADR-011) exposes no live
    // attempt count, so this is deliberately a breathing animation, not a real
    // 1-of-3 counter (overseer FLEET ruling #2a). Elapsed seconds give the user
    // a sense that work is still happening across the up-to-120s window.
    pulsePhase += 0.16f;   // ~1.2s period at 30 Hz
    const float alpha = 0.45f + 0.55f * (0.5f + 0.5f * std::sin(pulsePhase));
    progressLabel.setAlpha(alpha);

    const auto elapsedS = (juce::Time::currentTimeMillis() - workStartMs) / 1000;
    progressLabel.setText(
        juce::String(juce::CharPointer_UTF8("Working\xe2\x80\xa6 "))
            + juce::String(elapsedS) + "s  (auto-retries up to 3x)",
        juce::dontSendNotification);
}

// ── History ─────────────────────────────────────────────────────────────────
void PromptPanel::pushHistory(const juce::String& prompt)
{
    auto p = prompt.trim();
    if (p.isEmpty())
        return;

    // De-duplicate (juce_StringArray.h:352), then push to front (:217) so the
    // menu reads most-recent-first; cap the retained count (:346, :136).
    promptHistory.removeString(p);
    promptHistory.insert(0, p);
    while (promptHistory.size() > kHistoryMax)
        promptHistory.remove(promptHistory.size() - 1);

    // Mirror to the processor (C6) -- the persisted source of truth. This
    // panel already owns the dedup/cap policy above; the processor just
    // stores whatever list results, the same division of labour
    // PluginForgeProcessor::setUiStyle() has with its callers.
    processor.setPromptHistory(promptHistory);
}

void PromptPanel::showHistoryMenu()
{
    juce::PopupMenu menu;
    menu.setLookAndFeel(&getLookAndFeel());   // a menu is its own window and inherits nothing

    if (promptHistory.isEmpty())
    {
        menu.addItem(1, "(no history yet)", false, false);   // disabled
    }
    else
    {
        const int n = juce::jmin(kHistoryShown, promptHistory.size());
        for (int i = 0; i < n; ++i)
        {
            auto entry = promptHistory[i];
            auto label = entry.length() > 60 ? entry.substring(0, 60) + "..." : entry;
            menu.addItem(i + 1, label);   // itemId is 1-based index into promptHistory
        }
    }

    // showMenuAsync callback (juce_PopupMenu.h:725); anchor to the History button
    // via Options::withTargetComponent (:486). SafePointer keeps the async callback
    // safe if the panel is torn down while the menu is open.
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    menu.showMenuAsync(
        juce::PopupMenu::Options().withTargetComponent(historyButton),
        [safeThis](int result)
        {
            if (safeThis == nullptr || result <= 0)
                return;
            const int idx = result - 1;
            if (idx >= 0 && idx < safeThis->promptHistory.size())
            {
                // Sync the walking index to the clicked entry (C6) so a
                // subsequent up-arrow continues cycling from here rather than
                // restarting at the newest entry.
                safeThis->historyBrowseIndex = idx;
                safeThis->restoreFromHistory(safeThis->promptHistory[idx]);
            }
        });
}

void PromptPanel::restoreFromHistory(const juce::String& prompt)
{
    promptInput.setText(prompt, juce::dontSendNotification);
    promptInput.moveCaretToEnd();
    notifyIfHeightChanged();
    focusPrompt();
    promptInput.setBrowsingHistory(true);   // C6: lets up-arrow keep cycling
}

// ── Layout ──────────────────────────────────────────────────────────────────
void PromptPanel::OptionsButton::paintButton(juce::Graphics& g, bool highlighted, bool down)
{
    auto& lf = getLookAndFeel();
    lf.drawButtonBackground(g, *this, findColour(getToggleState() ? buttonOnColourId : buttonColourId),
                            highlighted, down);

    auto r = getLocalBounds().reduced(10, 0);
    const auto arrow = r.removeFromRight(10).toFloat().withSizeKeepingCentre(9.0f, 5.0f);
    r.removeFromRight(6);

    g.setColour(findColour(textColourOffId));
    g.setFont(lf.getTextButtonFont(*this, getHeight()));
    g.drawFittedText(getButtonText(), r, juce::Justification::centredLeft, 1);

    // Points the way the options will move: up to open, down to close.
    const bool up = ! getToggleState();
    juce::Path p;
    p.startNewSubPath(arrow.getX(), up ? arrow.getBottom() : arrow.getY());
    p.lineTo(arrow.getCentreX(), up ? arrow.getY() : arrow.getBottom());
    p.lineTo(arrow.getRight(), up ? arrow.getBottom() : arrow.getY());
    g.strokePath(p, juce::PathStrokeType(1.5f));
}

void PromptPanel::parentHierarchyChanged()
{
    applyThemeFont(promptInput, Theme::Type::body().withHeight(14.0f));
    applyThemeFont(modelField, Theme::Type::body());
}

int PromptPanel::inputHeight() const
{
    // Grows with the prompt, then scrolls.
    return juce::jlimit(Metrics::inputMinH, Metrics::inputMaxH, promptInput.getTextHeight() + 16);
}

int PromptPanel::collapsedHeight() const
{
    return Metrics::padTop + Metrics::inputMinH + Metrics::gap + Metrics::statusH + Metrics::gap;
}

int PromptPanel::preferredHeight() const
{
    return collapsedHeight() - Metrics::inputMinH + inputHeight()
           + (optionsOpen ? Metrics::optionsH + Metrics::gap : 0);
}

juce::Rectangle<int> PromptPanel::meterSlot() const
{
    return juce::Rectangle<int>(getWidth() - Metrics::padX - Metrics::meterW,
                                getHeight() - Metrics::gap - Metrics::statusH,
                                Metrics::meterW, Metrics::statusH)
        .withSizeKeepingCentre(Metrics::meterW, Metrics::meterH);
}

void PromptPanel::notifyIfHeightChanged()
{
    if (preferredHeight() != getHeight() && onHeightChanged)
        onHeightChanged();
}

void PromptPanel::setOptionsOpen(bool shouldBeOpen)
{
    optionsOpen = shouldBeOpen;
    optionsButton.setToggleState(optionsOpen, juce::dontSendNotification);
    for (auto* c : optionWidgets())
        c->setVisible(optionsOpen);
    notifyIfHeightChanged();
}

std::array<juce::Component*, 6> PromptPanel::optionWidgets()
{
    return { &familySelector, &refineSelector, &providerSelector, &modelField,
             &historyButton, &pathsButton };
}

void PromptPanel::updateOptionsLabel()
{
    // The two choices that decide what Generate will do stay readable while the
    // options are closed. A narrow bar has room for one: the mode, unless it is New.
    const auto family = selectedFamilyId() == "auto"
        ? juce::String(GenerationProfiles::resolveAuto(promptInput.getText(), PF_IS_SYNTH != 0).displayName)
        : familySelector.getText();
    const auto mode = refineSelector.getSelectedId();
    optionsButton.setButtonText(getWidth() < Metrics::narrowW ? (mode == 1 ? juce::String("Options") : refineSelector.getText())
        : family + (mode == 2 ? ", add" : mode == 3 ? ", redo" : mode == 4 ? ", plan" : ", new patch"));
}

void PromptPanel::resized()
{
    // Carved from the bottom, so a bar squeezed by a tiny window loses the options
    // before it loses Generate.
    const int gap = Metrics::gap;
    auto area = getLocalBounds().reduced(Metrics::padX, 0);
    area.removeFromBottom(gap);

    auto statusR = area.removeFromBottom(Metrics::statusH);
    statusR.removeFromRight(Metrics::meterW + 12);
    progressLabel.setBounds(statusR.removeFromRight(juce::jmin(240, statusR.getWidth() / 2)));
    statusLabel.setBounds(statusR);
    area.removeFromBottom(gap);

    auto row = area.removeFromBottom(inputHeight());
    generateButton.setBounds(row.removeFromRight(110).removeFromBottom(Metrics::inputMinH));
    row.removeFromRight(gap);
    optionsButton.setBounds(row.removeFromRight(getWidth() < Metrics::narrowW ? 84 : 170)
                                .removeFromBottom(Metrics::inputMinH));
    row.removeFromRight(gap);
    promptInput.setBounds(row);

    if (optionsOpen)
    {
        area.removeFromBottom(gap);
        auto opts = area.removeFromBottom(Metrics::optionsH);
        familySelector.setBounds(opts.removeFromLeft(150));
        opts.removeFromLeft(gap);
        refineSelector.setBounds(opts.removeFromLeft(80));
        opts.removeFromLeft(gap);
        pathsButton.setBounds(opts.removeFromRight(64));
        opts.removeFromRight(gap);
        historyButton.setBounds(opts.removeFromRight(68));
        opts.removeFromRight(gap);
        providerSelector.setBounds(opts.removeFromLeft(112));
        opts.removeFromLeft(gap);
        modelField.setBounds(opts);
    }

    updateOptionsLabel();
}

std::vector<std::pair<juce::String, juce::Rectangle<int>>> PromptPanel::partsForTest() const
{
    std::vector<std::pair<juce::String, juce::Rectangle<int>>> out;
    const std::pair<const char*, const juce::Component*> parts[] = {
        { "prompt", &promptInput }, { "options button", &optionsButton }, { "generate", &generateButton },
        { "family", &familySelector }, { "mode", &refineSelector }, { "provider", &providerSelector },
        { "model", &modelField }, { "history", &historyButton }, { "paths", &pathsButton },
        { "status", &statusLabel }, { "progress", &progressLabel } };
    for (const auto& [name, c] : parts)
        if (c->isVisible()) out.push_back({ name, c->getBounds() });
    return out;
}
