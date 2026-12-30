#include "PromptPanel.h"
#include "Theme.h"
#include "ForgeLookAndFeel.h"   // resolveThemeFont -- see its header comment
#include "PluginConfig.h"       // ADR-032 v1: provider/model + generate.py path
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

    pickUpGeneration();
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
    // What is being generated goes on without this window (GenerationWorker.h).
    processor.generationWorker().detach(*this);
    stopTimer();
}

// ── Submit ──────────────────────────────────────────────────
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

    stopped.clear();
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

    // Everything is read here and goes with the request: a choice made while it runs is for
    // the next one, and the worker can't read a component.
    GenerationWorker::Request request;
    request.prompt = text;
    request.action = action;
    request.kind   = PF_IS_SYNTH != 0 ? "instrument" : "effect";
    request.family = selectedFamilyId();
    request.designPlan = designPlan;
    request.script = generateScript;
    request.python = pythonExe;
    request.startedMs = workStartMs;
    if (const int refine = refineSelector.getSelectedId(); refine == 2 || refine == 3)
    {
        // Add or Redo. Without a patch to start from, it is a new one.
        request.mode        = PluginForgeProcessor::LoadMode::Iterate;
        request.priorSource = processor.currentSource().trim();
        request.refineMode  = refine == 2 ? "surgical" : "context";
    }
    // ADR-033: a plan's own provider and model come before the ones chosen here. Empty
    // leaves it to generate.py.
    request.provider = provider.isNotEmpty() ? provider : activeProvider;
    request.model    = model.isNotEmpty()    ? model    : activeModel;
    processor.generationWorker().submit(std::move(request));
}

void PromptPanel::generationEnded(const GenerationWorker::Outcome& outcome)
{
    stopWorking();
    generateButton.setEnabled(true);
    if (! outcome.ok)
        setError(outcome.error);
    setStatus(outcome.status);
    stopped = ! outcome.ok && outcome.error.isEmpty() ? outcome.status : juce::String();
    compiling = outcome.ok && outcome.request.action != "recommend";

    const auto& response = outcome.response;
    if (outcome.request.action == "recommend")
    {
        if (outcome.ok && onRecommendationReady)
            onRecommendationReady(response.getProperty("recommendation", {}),
                                  response.getProperty("provider", {}).toString(),
                                  response.getProperty("model", {}).toString());
        if (! outcome.ok && response.isObject() && onRecommendationFailure)
        {
            const bool mismatch = response.getProperty("reason", {}).toString() == "target_mismatch";
            onRecommendationFailure(outcome.error, ! mismatch, mismatch);
        }
        return;
    }

    lastPriorSourceRefused = ! outcome.ok && static_cast<bool>(response.getProperty("prior_source_refused", false));
    if (! outcome.ok)
        return;
    lastPriorSourceDropped = response.getProperty("prior_source_dropped", false);
    noteKnobCheck(response);
    if (outcome.request.number == processor.generationWorker().lastNumber())
        firstPatch = outcome.firstPatch;
}

void PromptPanel::pickUpGeneration()
{
    auto& worker = processor.generationWorker();
    if (const auto* request = worker.current())
    {
        // As it was left, so that a plan can be generated and a failure tried again.
        promptInput.setText(request->prompt, juce::dontSendNotification);
        setFamilyForTest(request->family);
        updateAutoFamilyLabel();
        const int refine = request->action == "recommend" ? 4 : request->refineMode == "surgical" ? 2
                                                            : request->refineMode == "context"  ? 3 : 1;
        if (refineSelector.isItemEnabled(refine))
            refineSelector.setSelectedId(refine, juce::dontSendNotification);
        updateActionButton();

        if (worker.isRunning())
        {
            generateButton.setEnabled(false);
            startWorking();
            workStartMs = request->startedMs;
            setStatus(request->action == "recommend" ? "Planning..." : "Generating...");
        }
    }
    worker.attach(*this);
}

void PromptPanel::requestUiFace(const juce::var& requestBody, const juce::String& key)
{
    // PF-078: the snapshot harness turns this off. Like a missing script, that is no face
    // and no message.
    if (uiFaceSuppressed || ! generateScript.existsAsFile())
        return;

    processor.generationWorker().askForFace(requestBody, generateScript, pythonExe,
        [safeThis = juce::Component::SafePointer<PromptPanel>(this), key](const juce::var& result)
        {
            if (safeThis != nullptr && safeThis->onUiFaceResult)
                safeThis->onUiFaceResult(key, result);
        });
}

void PromptPanel::patchIsLive(const juce::String& source, int load)
{
    auto& worker = processor.generationWorker();
    const bool earlier = load < worker.lastLoad();
    auto body = earlier ? juce::var() : std::exchange(firstPatch, juce::var());
    if (source.isEmpty() || body.getProperty("faust_code", {}).toString() != source)
        body = juce::var();   // only cancels
    // Read now and not when the window opened: turning this off has to work at once.
    else if (const auto second = PluginConfig::load().secondProvider; second.isNotEmpty())
        body.getDynamicObject()->setProperty("second_provider", second);

    worker.askForSecondVersion(body, generateScript, pythonExe,
        [safeThis = juce::Component::SafePointer<PromptPanel>(this), body](const juce::var& result)
        {
            if (safeThis != nullptr && safeThis->onSecondVersion)
                safeThis->onSecondVersion(body, result);
        });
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
    compiling = false;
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

    // A new path is for the next run, so it can't be changed during this one.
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
