#include "PluginEditor.h"
#include "GenerationWorker.h"
#include "Theme.h"
#include "UiIr.h"

namespace
{
// Faust's own diagnostic format, confirmed against a live compile error
// (FaustEngine.cpp:799 passes the literal filename "dsp" to
// createDSPFactoryFromString): "dsp<optional space>:<optional space><line>"
// appears once, near the start of the message. The spacing is NOT fixed
// across Faust versions -- this machine's Faust 2.85.9 emits "dsp:2 : ERROR
// : syntax error, unexpected IDENT" (no space before the first colon), while
// CI's installed Faust emits "dsp : 2 : ERROR : syntax error" (a space
// before it), discovered when this exact parse silently returned 0 in CI
// (PR #4's build-host run) despite passing locally -- so both spacings are
// tolerated rather than the one this machine happens to produce. Not every
// failure carries a line at all -- e.g. "the Faust program has no output"
// (FaustEngine.cpp:393) -- so this returns 0 (no line) rather than guessing,
// and CodeEditorPanel::highlightErrorLine() treats <= 0 as a no-op.
int parseFaustErrorLine(const juce::String& error)
{
    int i = error.indexOf("dsp");
    if (i < 0)
        return 0;
    i += 3;

    while (i < error.length() && error[i] == ' ')
        ++i;
    if (i >= error.length() || error[i] != ':')
        return 0;
    ++i;
    while (i < error.length() && error[i] == ' ')
        ++i;

    int line = 0;
    bool sawDigit = false;
    while (i < error.length() && juce::CharacterFunctions::isDigit(error[i]))
    {
        line = line * 10 + (error[i] - '0');
        sawDigit = true;
        ++i;
    }
    return sawDigit ? line : 0;
}

// What a saved face is filed under: the source it was made for.
juce::String sourceKey(const juce::String& source)
{
    return juce::String(source.hashCode64());
}

// ADR-035 §5/A3b. llm/ui_face.py's kind_of map only special-cases two exact
// lowercase strings -- "button" and "checkbutton" (PF-005: neither may render
// continuous) -- and "meter" (never a control). Every other value is treated
// as "continuous", so HSlider/VSlider/NumEntry share one string; there is
// nothing for the producer to key on among them and inventing a distinction
// here would be answering a question nobody asks. Verified against
// llm/ui_face.py's `_TOGGLE_KINDS`/`_NON_CONTROL_KINDS` sets.
juce::String kindToWireString(FaustEngine::Kind kind)
{
    switch (kind)
    {
        case FaustEngine::Kind::Button:      return "button";
        case FaustEngine::Kind::CheckButton: return "checkbutton";
        case FaustEngine::Kind::Meter:       return "meter";
        case FaustEngine::Kind::HSlider:
        case FaustEngine::Kind::VSlider:
        case FaustEngine::Kind::NumEntry:
        default:                              return "slider";
    }
}
}

PluginForgeEditor::PluginForgeEditor(PluginForgeProcessor& p)
    : AudioProcessorEditor(&p), processor(p),
      promptPanel(p), codeEditorPanel(p), paramGridPanel(p), keyboardPanel(p),
      sampleBrowserPanel([&p](const juce::File& file) { p.loadAuditionSample(file); },
                         [&p](int mode) { p.setAuditionMode(
                             static_cast<PluginForgeProcessor::AuditionMode>(mode)); }),
      reportPanel(p)
{
    // setLookAndFeel(&lnf), NOT setDefaultLookAndFeel: the latter is
    // process-global, and this plugin can share a process with the DAW and
    // other instances of itself (session 002 Part B, item B2). Set before any
    // child is added so nothing paints a frame under the stock JUCE
    // LookAndFeel first.
    setLookAndFeel(&lnf);

    setSize(kDefaultWindowW, kDefaultWindowH);

    // At the minimum width the title bar's buttons and the whole options row still
    // fit (EditorSessionTest scenario 61).
    setResizable(true, true);
    setResizeLimits(kMinWindowW, kMinWindowH, 1600, kMaxWindowH);

    addAndMakeVisible(promptPanel);
    addAndMakeVisible(paramGridPanel);

    // Conditional band since 2026-08-24 (item 1 of the generated-plugin-identity
    // work): laid out only for a patch that has actually declared a voice
    // contract, gated on the exact same FaustEngine::isInstrument() boolean
    // that already drives KeyboardPanel::setPlayable()'s dimming, below and in
    // resized()/updateWindowSizeForParams(). This retires the older design --
    // "always show it dimmed so nobody wonders if playing is possible" -- which
    // made sense for one shell hosting every patch, but stops making sense once
    // a generated effect is exported as its own standalone plugin: a dimmed
    // keyboard on a reverb is 80px of dead chrome explaining a synth case that
    // plugin will never hit. addChildComponent (not addAndMakeVisible): starts
    // invisible, matching voiceValid's own default-false until a patch compiles
    // (FaustEngine.h:338); resized() sets the real visibility every layout pass.
    addChildComponent(keyboardPanel);

    // The sample browser opens from its button or a dropped file, and is NOT tied
    // to the instrument boolean the way the keyboard is. It feeds
    // the audition input bus for auditioning a generated EFFECT against a real
    // source (PluginProcessor.h's "Sample audition" block, loadAuditionSample),
    // which is the opposite of the instrument case the keyboard boolean tracks.
    // Gating both bands on one boolean would hide the sample browser for
    // exactly the patches it exists to serve.
    addChildComponent(sampleBrowserPanel);

    addChildComponent(recommendationPanel);

    addChildComponent(compareStrip);
    compareStrip.onPick = [this](int i) { playVersion(i); };
    compareStrip.onKeep = [this]
    {
        const bool byKey = compareStrip.keepButton().hasKeyboardFocus(false);
        endComparison();
        if (byKey)
            promptPanel.focusPrompt();   // the button is gone, and focus has to be somewhere
    };
    promptPanel.onSecondVersion = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)]
        (juce::var first, juce::var second)
    {
        if (safeThis != nullptr) safeThis->offerSecondVersion(first, second);
    };

    // Last, so it covers the bands above. Hidden until something fails or the user
    // asks: this is a no-code tool and must not open on a wall of DSL.
    addChildComponent(codeEditorPanel);
    codeEditorPanel.onClose = [this] { setCodeViewVisible(false); };
    addChildComponent(reportPanel);
    reportPanel.onClose = [this] { setReportVisible(false); };
    closeSheetOnEscape(reportPanel);
    closeSheetOnEscape(promptPanel);
    closeSheetOnEscape(sampleBrowserPanel);
    promptPanel.onErrorChanged = [this] { showCurrentError(); };

    promptPanel.onRecommendationReady = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)]
        (const juce::var& plan, const juce::String& provider, const juce::String& model)
    {
        if (safeThis != nullptr)
            safeThis->recommendationPanel.setRecommendation(plan, provider, model);
    };
    promptPanel.onRecommendationFailure = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)]
        (const juce::String& message, bool allowBypass, bool targetMismatch)
    {
        if (safeThis != nullptr)
            safeThis->recommendationPanel.setFailure(message, allowBypass, targetMismatch);
    };
    promptPanel.onRecommendationInvalidated = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)]
    {
        if (safeThis != nullptr) safeThis->recommendationPanel.markStale();
    };
    // ADR-035 §5/A3b. Fires once per ui_face request, on the message thread,
    // with a non-object `response` on any failure. lastDerivedComponentsForUiFace
    // is set right before every requestUiFace() call, immediately above in
    // the compile-success callback -- see its own header comment for why
    // reading it back here is safe without a per-request stamp.
    promptPanel.onUiFaceResult = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)]
        (const juce::String& key, juce::var response)
    {
        if (safeThis == nullptr)
            return;
        if (key != sourceKey(safeThis->processor.currentSource()))
        {
            // The user switched versions while this was on its way. Ask again next time.
            if (safeThis->compareStrip.isVisible())
                for (int i = 0; i < 2; ++i)
                    if (auto& v = safeThis->compareStrip.version(i); key == sourceKey(v.code))
                        v.faceAsked = false;
            return;
        }
        if (! response.isObject())
            return;   // any failure: deterministic layout stays
        if (! static_cast<bool>(response.getProperty("success", false)))
            return;
        auto face = UiIr::parse(response.getProperty("face", {}));
        if (face.schema != 3)
            return;   // an explicit decline or an unparseable answer
        // Sections/theme/archetype come from the LLM; components stay
        // derived, never LLM-chosen (GENERATION_PLAN.md "Gap 5"):
        // Components::meter in particular is correct about a signal
        // ui_face.py never sees -- PF-052 discards meters one layer
        // upstream of the captured param table.
        face.components = safeThis->lastDerivedComponentsForUiFace;
        safeThis->paramGridPanel.applyUiIr(face);
        safeThis->applyGeneratedFace(face.theme);
        // Stamp the face with the key of the source it describes so a later
        // reopen re-applies it without a regenerate (ADR-035 A5). currentSource()
        // is the patch this face was produced for -- the request rode the
        // compile that committed it.
        safeThis->processor.setUiIr(
            face, key);
        // While a switch is compiling, what the leaving version comes back with is
        // already copied, so this has to reach the copy.
        if (auto& strip = safeThis->compareStrip; strip.isVisible() && key == sourceKey(strip.current().code))
            strip.current().face = face;
    };
    recommendationPanel.onGenerate = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)]
        (const juce::var& plan, const juce::String& provider, const juce::String& model)
    {
        if (safeThis != nullptr)
            safeThis->promptPanel.generateFromRecommendation(plan, provider, model);
    };
    recommendationPanel.onRetry = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)]
    {
        if (safeThis != nullptr) safeThis->promptPanel.retryRecommendation();
    };
    recommendationPanel.onGenerateDirect = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)]
    {
        if (safeThis != nullptr) safeThis->promptPanel.generateDirect();
    };
    recommendationPanel.onVisibilityChanged = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)](bool)
    {
        if (safeThis == nullptr) return;
        safeThis->updateWindowSizeForParams();
        safeThis->resized();
    };

    addAndMakeVisible(codeToggle);
    codeToggle.onClick = [this] { setCodeViewVisible(! codeEditorPanel.isVisible()); };

    addAndMakeVisible(reportToggle);
    reportToggle.setTooltip("Report a problem: save a file that lets us repeat it. Nothing is sent.");
    reportToggle.onClick = [this] { setReportVisible(! reportPanel.isVisible()); };

    addAndMakeVisible(samplesToggle);
    samplesToggle.setTooltip("Find or load a sample to play through the plugin. "
                             "You can also drop an audio file on the window.");
    samplesToggle.onClick = [this] { setSamplesVisible(! sampleBrowserPanel.isVisible()); };

    // Written through the PROCESSOR, not straight to the panel: it owns the stored
    // value and its callback applies it here, so the buttons, the state blob and a
    // second editor cannot diverge.
    using Style = ParamGridPanel::ControlStyle;
    static constexpr std::array<Style, 3> styles { Style::Faithful, Style::Rotary, Style::Horizontal };
    static constexpr std::array<const char*, 3> styleNames { "Auto", "Knobs", "Sliders" };
    static constexpr std::array<const char*, 3> styleTips {
        "Draw each control the way the patch asks for", "Draw every control as a knob",
        "Draw every control as a slider" };
    for (size_t k = 0; k < styleButtons.size(); ++k)
    {
        auto& b = styleButtons[k];
        b.setButtonText(styleNames[k]);
        b.setTooltip(styleTips[k]);
        b.setConnectedEdges((k > 0 ? juce::Button::ConnectedOnLeft : 0)
                            | (k + 1 < styleButtons.size() ? juce::Button::ConnectedOnRight : 0));
        b.onClick = [this, k] { processor.setUiStyle(ParamGridPanel::controlStyleName(styles[k])); };
        addAndMakeVisible(b);
    }
    for (auto* b : { &codeToggle, &samplesToggle, &reportToggle, &styleButtons[0], &styleButtons[1], &styleButtons[2] })
    {
        b->setToggleable(true);   // so a screen reader says whether it is on
        b->setColour(juce::TextButton::buttonOnColourId, Theme::textPrimary);
        b->setColour(juce::TextButton::textColourOnId,   Theme::background);
    }

    promptPanel.onHeightChanged = [this] { resized(); };

    // Come up in whatever style is stored, not the default -- a project reopened
    // with rotaries must not snap back to sliders. Applied before any compile, so
    // the first refreshParamKnobs already styles correctly.
    applyControlStyle(processor.uiStyle());

    // Keep a second open editor, and this one after a project load, in sync.
    // setStateInformation fires this before its restore recompile.
    processor.onUiStyleChanged = [safeThis = juce::Component::SafePointer<PluginForgeEditor>(this)]
        (const juce::String& styleName)
    {
        juce::MessageManager::callAsync([safeThis, styleName]
        {
            if (safeThis == nullptr) return;
            safeThis->applyControlStyle(styleName);
        });
    };

    startTimerHz(30);   // level-meter repaint tick (see timerCallback)

    // Dev-cockpit mirror (session 010 §7), armed 2026-08-12. OFF by default --
    // setCockpitStatePath() previously had no caller anywhere in the repo, so
    // cockpitEnabled was always false and dev-cockpit/server.py's /api/state
    // could only ever 503. Opt in with PLUGINFORGE_COCKPIT_STATE set to the path
    // server.py reads (its STATE_FILE, hardcoded to /tmp/pluginforge_state.json)
    // to enable the read-only mirror the /cockpit skill expects.
    auto cockpitPath = juce::SystemStats::getEnvironmentVariable("PLUGINFORGE_COCKPIT_STATE", {});
    if (cockpitPath.isNotEmpty())
        setCockpitStatePath(cockpitPath);

    // ── Route the processor's compile callbacks to the child panels ──────────
    // Both fire on FaustEngine's compile thread (see PluginProcessor.h), so each
    // hops to the message thread via SafePointer + callAsync before touching any
    // child component — the same contract PromptPanel's own callbacks follow.
    // safeThis is only ever dereferenced inside the callAsync lambda, which runs
    // on the message thread (the thread that also runs this editor's destructor).
    juce::Component::SafePointer<PluginForgeEditor> safeThis(this);

    processor.onEmptyProjectLoaded = [safeThis]
    {
        juce::MessageManager::callAsync([safeThis]
        {
            if (safeThis != nullptr && safeThis->compareStrip.isVisible())
                safeThis->endComparison();
        });
    };

    // Surface a Faust compile failure (as opposed to an LLM-generation failure,
    // handled inside PromptPanel) in the status line. Uses the canonical
    // onFaustCompileFailure name; the deprecated onFaustCompileError alias in
    // PluginProcessor.h is now assigned by nothing and can be removed.
    processor.onFaustCompileFailure = [safeThis, &processor = processor]
        (const juce::String& error, const juce::String& attemptedSource)
    {
        juce::MessageManager::callAsync([safeThis, error, attemptedSource, load = processor.loadReporting()]
        {
            if (safeThis != nullptr && safeThis->processor.heardOf(load))
                safeThis->patchFailed(error, attemptedSource, load);
        });
    };

    // True ready status (ADR-011 point E): fires on the compile thread once the
    // JIT DSP and remapped params are about to go live. Status text goes to the
    // PromptPanel; the param list drives ParamGridPanel's knobs.
    processor.onFaustCompileSuccess =
        [safeThis, &processor = processor](const FaustEngine::ParamList& params)
    {
        // Copy the list into the callAsync capture — the reference is only valid
        // for the duration of this compile-thread call.
        juce::MessageManager::callAsync([safeThis, params, load = processor.loadReporting()]
        {
            if (safeThis != nullptr && safeThis->processor.heardOf(load))
                safeThis->patchWentLive(params, load);
        });
    };

    // PF-082: REAPER (and any other VST3 host following the standard
    // IPlugView lifecycle) destroys and recreates this editor on tab-away /
    // tab-back -- `removed()` drops the JUCE ContentWrapperComponent,
    // `attached()` later calls createEditor() fresh (see
    // juce_audio_plugin_client_VST3.cpp). The processor is untouched by
    // this, so currentFaustSource/currentUiIr/the published params all
    // survive -- but nothing above re-asked for them, because the ONLY code
    // that has ever built the grid or attached a face is the compile-success
    // callback above, which fires on a COMPILE, not a construction. A
    // reopen is not a compile, so every other editor construction left the
    // grid at its freshly-constructed empty state: no controls, no face, no
    // title but the literal "PluginForge", and updateWindowSizeForParams()
    // then shrinks the window to its empty-grid height on top of that --
    // which is what reads as "the GUI disappeared".
    //
    // The fix is symmetric with what CodeEditorPanel and PromptPanel already
    // do in their own constructors (re-seed from the processor's source of
    // record) -- this just does it for the one panel that carries the
    // plugin's entire appearance. Guarded on a non-empty snapshot so a
    // brand-new project (nothing has ever compiled) takes none of this path
    // and stays exactly as before: an empty grid is correct there.
    const auto atOpen = processor.unheardReport();   // before the patch, which can only be newer
    if (const auto replay = processor.lastPublishedParamsForReplay(); ! replay.empty())
    {
        rebuildGridAndFace(replay);
        updateWindowSizeForParams();
        resized();
        const bool instrument = processor.isInstrumentForTest();
        keyboardPanel.setPlayable(instrument);
    }

    if (processor.holdsNewerProject())
        promptPanel.setStatus("This project needs a newer Incant Audio. Saving keeps it unchanged.");

    // Later, so that what the prompt bar picked up is shown first (GenerationWorker::attach).
    juce::MessageManager::callAsync([safeThis, atOpen = atOpen ? atOpen->load : 0]
    {
        if (safeThis != nullptr)
            safeThis->catchUp(atOpen);
    });
}

void PluginForgeEditor::catchUp(int atOpen)
{
    const auto report = processor.unheardReport();
    if (! report || ! processor.heardOf(report->load))
        return;
    if (report->error.isNotEmpty())
        patchFailed(report->error, report->source, report->load);
    // The constructor has shown the patch, unless it came after that. A generated one has
    // more to come: a face, a warning, a second version. Not another, or opening a window
    // could cost a model call.
    else if (report->load != atOpen || report->load == processor.generationWorker().lastLoad())
        patchWentLive(processor.lastPublishedParamsForReplay(), report->load);
    else if (promptPanel.saysCompiling())
        promptPanel.setStatus("Ready.");   // what was generated has been replaced since
}

void PluginForgeEditor::patchFailed(const juce::String& error, const juce::String& attemptedSource, int load)
{
    auto& strip = compareStrip;
    // An earlier load than the switch says nothing about it: the picked version
    // is still on its way.
    if (strip.isVisible() && strip.isSwitching() && load >= switchLoad)
    {
        const int tried = strip.pendingIndex();
        strip.setPending(-1);   // the patch that was playing still is
        if (load == switchLoad)
        {
            strip.markBroken(tried);
            promptPanel.setStatus("That version didn't compile, so the other one is still playing.");
            return;
        }
    }
    if (error == PluginForgeProcessor::kDroppedForProject)
    {
        promptPanel.setStatus(error);
        return;
    }
    promptPanel.setStatus("The new patch didn't compile.");
    // What was ATTEMPTED, not the source of record: PF-022 keeps
    // currentSource() at the last patch that compiled, and the marked line
    // would point into unrelated code.
    codeEditorPanel.showFailedSource(attemptedSource, parseFaustErrorLine(error));
    promptPanel.setError(error);
}

void PluginForgeEditor::patchWentLive(const FaustEngine::ParamList& params, int load)
{
    // A project came while this patch went live (PF-105). This one plays until the project's
    // own does, or on, if there is none or it fails. So its knobs are shown, but nothing is
    // kept or asked for, since that would be under the project's name.
    if (processor.projectOpenedSince(load))
    {
        if (compareStrip.isVisible())
            endComparison();
        rebuildGridAndFace(params, false);
        updateWindowSizeForParams();
        resized();
        if (processor.currentSource().isEmpty())
            promptPanel.setStatus("An empty project was opened. The patch from before it is still playing.");
        return;
    }

    // `params` is the PER-SLOT view: POOL_SIZE entries, most of them the
    // unused-slot sentinel. Counting size() here would report "64 params
    // mapped" for every patch. The occupied slots are the ones with a
    // live zone -- the same discriminator the grid skips on.
    int numParams = 0;
    for (const auto& p : params)
        if (p.zone != nullptr)
            ++numParams;
    auto status = juce::String(juce::CharPointer_UTF8("Ready \xe2\x80\x94 DSP live, "))
                  + juce::String(numParams)
                  + (numParams == 1 ? " param mapped." : " params mapped.");
    // Refine was asked for but generate.py had to drop the prior source
    // (token-budget overflow, generate.py:381-386): this generation is a
    // full regen, not a refinement, and the user deserves to know. The
    // flag is published by PromptPanel's worker on the message thread
    // before the JIT compile starts, so it is settled by the time this
    // compile-success callback hops to the message thread.
    if (promptPanel.priorSourceDroppedForTest())
        status += "  (prior source dropped — refine became a fresh generation)";
    if (const auto warning = promptPanel.knobWarning(processor.currentSource());
        warning.isNotEmpty())
        status += "  Warning: " + warning + ".";
    if (promptPanel.stoppedFor(load))
        status = "Stopped generating, because another project was opened.  " + status;
    promptPanel.setStatus(status);
    const auto source = processor.currentSource();
    auto& strip = compareStrip;
    if (strip.isVisible())
    {
        // Anything but the version just picked is another project or a new patch.
        if (strip.isSwitching() && load == switchLoad && source == strip.version(strip.pendingIndex()).code)
            strip.setPlaying(strip.pendingIndex());
        else
            endComparison();
    }

    const auto rebuild = rebuildGridAndFace(params);
    const UiIr::Layout& layoutToApply = rebuild.layout;
    const bool haveCachedFace = rebuild.usedCachedFace;

    // ADR-035 §5/A3b: post-compile UI face request, queued on
    // PromptPanel's own worker (requestUiFace() -- see its header
    // comment for why this rides the SAME thread generate/recommend
    // already use rather than a second one). Bounded, additive,
    // non-blocking -- the deterministic layout above is ALREADY live
    // on screen by this point; this call can only improve on it
    // later (if/when a result arrives via onUiFaceResult below),
    // never regress what is showing right now. Every failure path
    // (no script resolved, timeout, malformed JSON, an explicit
    // schema-0 decline) leaves it exactly as applied above -- see
    // llm/ui_face.py's "never a broken face, never bad audio".
    //
    // Skipped entirely when a cached face was just restored (ADR-035
    // A5): the accepted face is already on screen and re-requesting it
    // would only spend quota to reproduce it.
    // Switching back and forth asks once for each version.
    const bool asked = strip.isVisible() && std::exchange(strip.current().faceAsked, true);
    if (! haveCachedFace && ! asked)
    {
        juce::Array<juce::var> paramsJson;
        for (const auto& p : params)
        {
            if (p.zone == nullptr)
                continue;   // unoccupied slot, same skip as numParams above
            auto* obj = new juce::DynamicObject();
            obj->setProperty("label", juce::String(p.label));
            obj->setProperty("kind", kindToWireString(p.kind));
            obj->setProperty("group", juce::String(p.group));
            obj->setProperty("min", p.min);
            obj->setProperty("max", p.max);
            obj->setProperty("unit", juce::String(p.unit));
            paramsJson.add(juce::var(obj));
        }

        // Mirrors ui_face.py's own precondition (`not params` raises)
        // and skips the call entirely rather than sending a request
        // certain to be rejected -- a 6-param minimum-populated patch
        // is also below MIN_SECTIONS=2's floor most of the time, but
        // that judgment belongs to the producer/validator, not here.
        // (Runtime resolution -- generate.py/python3 -- is now
        // PromptPanel's own concern; requestUiFace() no-ops silently
        // if it hasn't resolved, same as any other failure path.)
        if (! paramsJson.isEmpty())
        {
            auto* reqObj = new juce::DynamicObject();
            reqObj->setProperty("action", "ui_face");
            reqObj->setProperty("params", paramsJson);
            reqObj->setProperty("is_instrument", processor.isInstrumentForTest());
            // The prompt that made this patch, not what is in the box now:
            // that may be a draft the user never sent.
            // Best-effort context for the LLM (archetype/tone cues),
            // not a validated or identity-bearing field -- ui_face.py
            // reads it as free text with a "" default and never
            // rejects on it, same treatment as generate.py's own
            // prompt field.
            reqObj->setProperty("prompt", processor.livePrompt());
            const auto provider = promptPanel.currentProvider();
            const auto model = promptPanel.currentModel();
            // Omitted when empty -- an explicit "" would defeat
            // generate.py's request.get("provider", DEFAULT_PROVIDER)
            // fallback, same reasoning as PromptPanel.cpp:1021-1028.
            if (provider.isNotEmpty()) reqObj->setProperty("provider", provider);
            if (model.isNotEmpty())    reqObj->setProperty("model", model);

            // Read back by onUiFaceResult (set once in the
            // constructor) once the request completes -- see
            // lastDerivedComponentsForUiFace's header comment.
            lastDerivedComponentsForUiFace = rebuild.derivedComponents;
            promptPanel.requestUiFace(juce::var(reqObj), sourceKey(source));
        }
    }
    // After the face request above, so the worker takes that one first. A second
    // version can take minutes.
    promptPanel.patchIsLive(source, load);
    // The source of record is committed in the same success branch that
    // fires this callback (PluginProcessor.cpp:180-181), so by the time
    // this message-thread hop runs, currentSource() is the patch that
    // just went live. Pushed unconditionally, even while the view is
    // hidden, so revealing it is instant and never shows a stale patch.
    codeEditorPanel.showSource(processor.currentSource());
    promptPanel.clearError();
    // Same "source of record already committed" reasoning as showSource()
    // above: a patch just went live, so Add/Redo now have something to
    // add to or redo from. The panel's OWN constructor already seeds this
    // from processor.currentSource() (covers a DAW project load, which
    // completes before this callback is even wired up) — this call is
    // what unlocks the modes within a session, after the FIRST generation.
    promptPanel.setRefineModesAvailable(
        processor.currentSource().isNotEmpty());
    updateWindowSizeForParams();
    // Belt-and-suspenders with the line above, same reason
    // setCodeViewVisible() pairs the two calls: JUCE's setSize() only
    // triggers resized() when width or height actually CHANGE, and an
    // instrument <-> effect transition does not guarantee that -- the
    // grid's own height can coincidentally absorb the keyboard band's
    // 80px. Found live: recompiling an instrument straight after
    // another compile could leave keyboardPanel invisible (stale from
    // the previous resized() call) even though this patch IS an
    // instrument, and focusForPlaying() below would then grab focus on
    // a non-showing component -- a real jassert in
    // juce_Component.cpp's grabKeyboardFocus(), not a hypothetical
    // one. An explicit call makes keyboardPanel's visibility and
    // bounds authoritative regardless of whether setSize() no-opped.
    resized();

    // Run setPlayable() HERE rather than waiting for the next 30Hz
    // timerCallback tick: focusForPlaying() below needs the widget
    // already enabled, since JUCE does not grant keyboard focus to a
    // disabled component, and the timer could still be a frame away.
    // Idempotent (KeyboardPanel::setPlayable's own guard), so this
    // and the timer's regular poll never fight each other.
    const bool instrument = processor.isInstrumentForTest();
    keyboardPanel.setPlayable(instrument);
    if (instrument)
        // "Click the piano first" for the single most common case --
        // a synth just finished generating -- rather than only via
        // the general keyStateChanged forwarding below, which still
        // depends on where focus already happens to be (see that
        // override's own comment for the fuller story).
        keyboardPanel.focusForPlaying();
}

PluginForgeEditor::FaceRebuildResult
PluginForgeEditor::rebuildGridAndFace(const FaustEngine::ParamList& params, bool ofProject)
{
    paramGridPanel.refreshParamKnobs(params);
    // ADR-022 Track 1.2: derive a sectioned layout purely from Faust group
    // nesting already present in `params` -- no prompt change, no LLM
    // involvement. Called unconditionally; deriveLayoutFromGroups itself
    // leaves `sections` empty when sectioning would not help, and applyUiIr's
    // own "sections.empty()" branch is already the "render the flat grid"
    // path (ADR-029 §4), so an ungrouped or sparse patch is unaffected
    // byte-for-byte.
    const auto derivedLayout = ParamGridPanel::deriveLayoutFromGroups(
        params, processor.isInstrumentForTest());

    // ADR-035 A5: a reopened PROJECT carries the face it was saved with in
    // the state blob, keyed to the source it describes. PF-082 generalises
    // the same lookup to a reopened WINDOW: `params` may be arriving from
    // either a fresh compile or processor.lastPublishedParamsForReplay(), and
    // in both cases the right face is whatever is cached for the CURRENT
    // source, if anything is.
    const juce::String key = sourceKey(processor.currentSource());
    const UiIr::Layout cachedFace = processor.uiIrForRestoredSource(key);
    const bool haveCachedFace = ofProject && cachedFace.schema == 3;

    const UiIr::Layout& layoutToApply = haveCachedFace ? cachedFace : derivedLayout;
    paramGridPanel.applyUiIr(layoutToApply);
    // ADR-035 Step 3: dress paramGridPanel in the layout's theme.
    // deriveLayoutFromGroups() only ever produces the Ember default, so
    // absent a cached face this is a no-op detach -- a later ui_face result
    // (compile path only, see onFaustCompileSuccess below) may still swap in
    // a real theme via these same two calls.
    applyGeneratedFace(layoutToApply.theme);
    // Hand the layout back to the processor so it rides the state blob,
    // stamped with the key of the source it describes (ADR-035 A5). Also
    // correct on a reopen: re-stamping what was already stored is a no-op.
    if (ofProject)
        processor.setUiIr(layoutToApply, key);

    return { layoutToApply, haveCachedFace, derivedLayout.components };
}

void PluginForgeEditor::applyControlStyle(const juce::String& styleName)
{
    const auto s = ParamGridPanel::controlStyleFromName(styleName);
    paramGridPanel.setControlStyle(s);

    styleButtons[0].setToggleState(s == ParamGridPanel::ControlStyle::Faithful,   juce::dontSendNotification);
    styleButtons[1].setToggleState(s == ParamGridPanel::ControlStyle::Rotary,     juce::dontSendNotification);
    styleButtons[2].setToggleState(s == ParamGridPanel::ControlStyle::Horizontal, juce::dontSendNotification);

    // The two styles want different content heights, so the window follows.
    updateWindowSizeForParams();
}

void PluginForgeEditor::setCodeViewVisible(bool shouldBeVisible)
{
    openedByError = false;
    if (shouldBeVisible)
    {
        setReportVisible(false);   // it covers the same place
        codeEditorPanel.setCodeShown(true);
    }
    showSheet(shouldBeVisible);
}

void PluginForgeEditor::setReportVisible(bool shouldBeVisible)
{
    if (reportPanel.isVisible() == shouldBeVisible)
        return;
    reportPanel.setVisible(shouldBeVisible);
    reportToggle.setToggleState(shouldBeVisible, juce::dontSendNotification);
    resized();
    if (shouldBeVisible)
        reportPanel.open(promptPanel.currentError());
    else
        promptPanel.focusPrompt();
}

void PluginForgeEditor::showCurrentError()
{
    const auto& error = promptPanel.currentError();
    if (error.isNotEmpty())
        processor.events.add("an error was shown");
    if (error.isEmpty())
    {
        // Back to the live patch. Only a sheet that a failure opened closes by itself.
        codeEditorPanel.showSource(processor.currentSource());
        codeEditorPanel.setError({});
        if (openedByError)
            showSheet(false);
        openedByError = false;
        return;
    }

    if (! codeEditorPanel.isVisible())
        openedByError = true;
    codeEditorPanel.setError(error);
    showSheet(true);
}

void PluginForgeEditor::closeSheetOnEscape(juce::Component& root)
{
    for (auto* child : root.getChildren())
        if (auto* box = dynamic_cast<juce::TextEditor*>(child))
            box->onEscapeKey = [this] { keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)); };
}

void PluginForgeEditor::showSheet(bool shouldBeVisible)
{
    if (! shouldBeVisible)
        codeEditorPanel.setCodeShown(false);   // the next failure may have no code to show
    codeEditorPanel.setVisible(shouldBeVisible);
    codeToggle.setToggleState(shouldBeVisible, juce::dontSendNotification);
    resized();
}

void PluginForgeEditor::offerSecondVersion(const juce::var& first, const juce::var& second)
{
    if (! static_cast<bool>(second.getProperty("success", false)))
    {
        // Usually there is no second model, which is not worth interrupting anyone for.
        juce::Logger::writeToLog("PluginForge: no second version: "
                                 + second.getProperty("reason", "no answer").toString());
        return;
    }
    const auto read = [&second](const juce::var& from, const char* which)
    {
        CompareStrip::Version v;
        v.code     = from.getProperty("faust_code", {}).toString();
        v.provider = from.getProperty("provider", {}).toString();
        v.model    = from.getProperty("model", {}).toString();
        const auto check = second.getProperty("checks", {}).getProperty(which, {});
        v.check = check.getProperty("status", "unchecked").toString();
        if (const auto* why = check.getProperty("why", {}).getArray())
            for (const auto& line : *why)
                v.why.add(line.toString());
        return v;
    };
    auto a = read(first, "first"), b = read(second, "second");
    if (a.code != processor.currentSource() || b.code.isEmpty() || b.code == a.code || b.check == "unsafe")
        return;
    promptPanel.noteKnobCheck(second);
    a.faceAsked = true;   // when it went live
    compareStrip.begin(std::move(a), std::move(b));
    showBand(compareStrip, chrome.compareH, true);
}

void PluginForgeEditor::uiFaceResultForTest(const juce::String& code, const juce::var& response)
{
    promptPanel.onUiFaceResult(sourceKey(code), response);
}

void PluginForgeEditor::playVersion(int index)
{
    if (compareStrip.isSwitching() || index == compareStrip.playingIndex())
        return;
    matchLoudness();   // the last word on the version that is leaving
    auto& leaving = compareStrip.current();
    leaving.values = processor.currentSlotValues();
    leaving.face   = processor.uiIr();

    const auto& next = compareStrip.version(index);
    PluginForgeProcessor::Resume resume;
    resume.values = next.values;
    resume.gain   = Loudness::gainToMatch(next.loudness, leaving.loudness);
    if (next.face.schema == 3)   // or the grid would ask for one again
    {
        resume.face    = next.face;
        resume.faceKey = sourceKey(next.code);
    }
    compareStrip.setPending(index);
    switchLoad = processor.loadFaustCode(next.code, processor.livePrompt(), PluginForgeProcessor::LoadMode::Fresh,
                                         processor.currentFamily(), processor.currentFamilySource(), resume);
}

void PluginForgeEditor::endComparison()
{
    processor.endMatching();
    showBand(compareStrip, chrome.compareH, false);
}

void PluginForgeEditor::matchLoudness()
{
    if (! compareStrip.isVisible() || compareStrip.isSwitching())
        return;
    // Until this version has been heard for a moment, what was measured last time stands.
    if (const auto now = processor.loudness(); now.heard >= Loudness::kEnough)
        compareStrip.current().loudness = now;
    processor.setMatchGain(Loudness::gainToMatch(compareStrip.current().loudness,
                                                 compareStrip.other().loudness));
}

void PluginForgeEditor::setSamplesVisible(bool shouldBeVisible)
{
    if (sampleBrowserPanel.isVisible() == shouldBeVisible)
        return;

    samplesToggle.setToggleState(shouldBeVisible, juce::dontSendNotification);
    showBand(sampleBrowserPanel, chrome.samplesH, shouldBeVisible);
}

void PluginForgeEditor::showBand(juce::Component& band, int height, bool shouldBeVisible)
{
    band.setVisible(shouldBeVisible);

    // The window grows by the band, from whatever size the user gave it, and
    // gives back what it grew.
    const int now  = getHeight();
    auto& grew = band.getProperties();
    const int step = shouldBeVisible ? juce::jlimit(0, chrome.band(height, true), tallestWindow() - now)
                                     : juce::jmax(-static_cast<int>(grew["grewBy"]),
                                                  juce::jmin(0, kDefaultWindowH - now));
    grew.set("grewBy", step);
    setSize(getWidth(), now + step);
    resized();
}

int PluginForgeEditor::tallestWindow() const
{
    // Generate is at the bottom, so a window taller than the screen would lose it.
    // The margin is for the title bar the host or the desktop adds.
    constexpr int kFrame = 60;
    const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect(getScreenBounds());
    return display == nullptr ? kMaxWindowH
                              : juce::jlimit(kMinWindowH, kMaxWindowH, display->userArea.getHeight() - kFrame);
}

bool PluginForgeEditor::isInterestedInFileDrag(const juce::StringArray& files)
{
    return sampleBrowserPanel.isInterestedInFileDrag(files);
}

void PluginForgeEditor::filesDropped(const juce::StringArray& files, int x, int y)
{
    // Show the browser too: that is where the outcome is reported.
    setSamplesVisible(true);
    sampleBrowserPanel.filesDropped(files, x, y);
}

int PluginForgeEditor::windowHeightForContent() const
{
    // Past kMaxGridRows the knobs scroll instead of growing the window.
    const auto& c = chrome;
    const int gridH = juce::jmin(paramGridPanel.preferredContentHeight(),
                                 kMaxGridRows * ParamGridPanel::kCellH);
    const int baseH = juce::jmax(kDefaultWindowH,
                                 c.titleH + c.padY * 2 + gridH
                                     + promptPanel.collapsedHeight());
    const int winH  = baseH
                      + c.band(c.recommendationH, recommendationPanel.isVisible())
                      + c.band(c.samplesH,        sampleBrowserPanel.isVisible())
                      + c.band(c.keyboardH,       processor.isInstrumentForTest())
                      + c.band(c.compareH,        compareStrip.isVisible());
    return juce::jmin(winH, tallestWindow());
}

void PluginForgeEditor::updateWindowSizeForParams()
{
    setSize(getWidth(), windowHeightForContent());   // synchronously triggers resized() below
}

PluginForgeEditor::~PluginForgeEditor()
{
    // MUST be first: ~LookAndFeel() asserts if any Component still points at
    // it, and this editor's own children still do until this line runs
    // (session 002 Part B, item B2; docs/sessions/002-handoff-README.md).
    //
    // paramGridPanel points at `faceLnf` (not `lnf`) whenever a generated face
    // is active — detach it here too. `faceLnf` is declared before
    // `paramGridPanel` so reverse-order destruction would tear the panel down
    // first regardless, but the panel also gets `setLookAndFeel(&*faceLnf)`
    // mid-life in applyGeneratedFace(), and being explicit at both ends keeps
    // the one contract in one shape (ADR-035 Step 3).
    paramGridPanel.setLookAndFeel(nullptr);
    setLookAndFeel(nullptr);

    // PF-083: the constructor installs three processor callbacks
    // (onUiStyleChanged, onFaustCompileFailure, onFaustCompileSuccess), each
    // capturing a SafePointer<PluginForgeEditor> to `this`. The SafePointer
    // already makes a late firing harmless rather than a use-after-free -- but
    // "harmless" is not the same as "handled": a compile that finishes after
    // this destructor runs still fires the callback, the SafePointer resolves
    // to nullptr, and the result (status text, grid refresh, the style sync)
    // is silently dropped on the floor instead of just not applying to a dead
    // editor. Clear all three explicitly so the processor's callback slots
    // are empty the instant this editor stops existing, rather than lingering
    // bound to a SafePointer whose only job left is to no-op.
    processor.onUiStyleChanged = nullptr;
    processor.onFaustCompileFailure = nullptr;
    processor.onFaustCompileSuccess = nullptr;
    processor.onEmptyProjectLoaded = nullptr;
    processor.endMatching();   // a comparison ends with its window
}

// ADR-035 Step 3. See the header for the contract; the lifetime reasoning is in
// GeneratedFaceLookAndFeel.h. Detach-then-rebuild order matters: the panel must
// never hold a WeakReference to a GeneratedFaceLookAndFeel that is about to be
// freed, so setLookAndFeel(nullptr) precedes faceLnf.reset() every time.
void PluginForgeEditor::applyGeneratedFace(const UiIr::Theme& theme)
{
    paramGridPanel.setLookAndFeel(nullptr);
    faceLnf.reset();

    const bool active = (theme != UiIr::Theme {});
    if (active)
    {
        faceLnf = std::make_unique<GeneratedFaceLookAndFeel>(theme);
        paramGridPanel.setLookAndFeel(faceLnf.get());
    }

    // A3d fix: applyPresentation() (ParamGridPanel.cpp) hardcodes each
    // slider's accent-bearing colours at BUILD time, before this compile's
    // face -- if any -- is known (this function runs after
    // refreshParamKnobs()/applyUiIr() in the compile-success callback above).
    // Without this call a real face's accent themes the LookAndFeel's scheme
    // correctly but never reaches an actual widget, silently shadowed by the
    // older ADR-022 heuristic. GeneratedFaceLookAndFeel::resolvedAccent() runs
    // the SAME validation the LookAndFeel constructor above just used, so the
    // colour handed to the grid always matches what it just themed itself
    // with. On detach (`active == false`) the second argument is unused --
    // setFaceAccent() reverts to the panel's own currentPalette instead.
    paramGridPanel.setFaceAccent(
        active, active ? GeneratedFaceLookAndFeel::resolvedAccent(theme) : juce::Colour());
}

// ── Test-only forwarders ────────────────────────────────────────────────────
// See the header for why these are forwarders rather than panel accessors.
void PluginForgeEditor::submitPromptForTest(const juce::String& text)
{
    promptPanel.submitPromptForTest(text);
}

juce::String PluginForgeEditor::statusTextForTest() const
{
    return promptPanel.statusTextForTest();
}

juce::String PluginForgeEditor::errorTextForTest() const
{
    return promptPanel.errorTextForTest();
}

int PluginForgeEditor::gridControlCountForTest() const
{
    return paramGridPanel.controlCountForTest();
}

int PluginForgeEditor::gridRefreshCountForTest() const
{
    return paramGridPanel.refreshCountForTest();
}

ParamGridPanel::WidgetKind PluginForgeEditor::gridControlKindForTest(int i) const
{
    return paramGridPanel.controlKindForTest(i);
}

juce::String PluginForgeEditor::gridControlLabelForTest(int i) const
{
    return paramGridPanel.controlLabelForTest(i);
}

juce::String PluginForgeEditor::gridControlGroupForTest(int i) const
{
    return paramGridPanel.controlGroupForTest(i);
}

juce::String PluginForgeEditor::gridControlStyleForTest(int i) const
{
    return paramGridPanel.controlStyleForTest(i);
}

juce::String PluginForgeEditor::gridControlOrientationForTest(int i) const
{
    return paramGridPanel.controlOrientationForTest(i);
}

double PluginForgeEditor::gridControlValueForTest(int i) const
{
    return paramGridPanel.controlValueForTest(i);
}

juce::String PluginForgeEditor::gridControlTextForTest(int i) const
{
    return paramGridPanel.controlTextForTest(i);
}

juce::Colour PluginForgeEditor::gridControlWidgetColourForTest(int i, int colourId) const
{
    return paramGridPanel.controlWidgetColourForTest(i, colourId);
}

juce::String PluginForgeEditor::gridControlLabelFontNameForTest(int i) const
{
    return paramGridPanel.controlLabelFontNameForTest(i);
}

int PluginForgeEditor::gridChipSelectedIndexForTest(int i) const
{
    return paramGridPanel.chipSelectedIndexForTest(i);
}

void PluginForgeEditor::clickGridChipForTest(int i, int chipIndex) const
{
    paramGridPanel.clickChipForTest(i, chipIndex);
}

void PluginForgeEditor::timerCallback()
{
    // Instant attack, exponential release — the standard meter ballistics that
    // read well at 30fps. Relaxed load matches the relaxed store in processBlock;
    // a one-block-stale value is invisible at meter timescales.
    auto peak = processor.outputLevel.load(std::memory_order_relaxed);
    displayLevel = (peak > displayLevel) ? peak : displayLevel * 0.85f;
    repaint(meterBounds);
    matchLoudness();

    // Same 30Hz tick, no second timer (fact #7 / PluginProcessor.h's
    // isInstrumentForTest() comment): enable the keyboard only for a patch
    // that actually declares a voice contract. setPlayable() is idempotent, so
    // polling it unconditionally here costs nothing when nothing changed.
    keyboardPanel.setPlayable(processor.isInstrumentForTest());

    // Output-guard edge detection. The guard latches on the audio thread; this
    // is the only place the UI learns about it. Written on transition only (see
    // wasOutputMuted) so a compile error message isn't overwritten 30x/second.
    const bool nowMuted = processor.isOutputMuted();
    if (nowMuted != wasOutputMuted)
    {
        wasOutputMuted = nowMuted;
        processor.events.add(nowMuted ? "the sound was muted" : "the sound came back");
        if (nowMuted)
        {
            const auto why = processor.outputTrip() == OutputGuard::Trip::NonFinite
                                 ? "produced NaN/Inf"
                                 : "ran away to full scale";
            promptPanel.setStatus(juce::String("DSP MUTED - output ") + why
                                      + ". Generate again to reset.");
            juce::Logger::writeToLog(
                juce::String("PluginForge: OutputGuard MUTED, output ") + why);
        }
        else
        {
            // PF-074 follow-on: the clearing transition previously had no
            // record anywhere -- only the engaging one set a UI string, so
            // there was no way to tell "never muted" apart from "muted, then
            // cleared by the next successful compile" after the fact.
            juce::Logger::writeToLog("PluginForge: OutputGuard cleared (new compile succeeded)");
        }
    }

    // Dev-cockpit state export: every third tick (~10Hz), and only while armed —
    // setCockpitStatePath() must have been called with a non-empty path. Default
    // OFF, so tests and headless builds never write /tmp/pluginforge_state.json
    // unless a caller opted in. Written from the message thread, never from
    // audio. Fail-open: a write error does not interrupt the UI tick.
    if (cockpitEnabled && !cockpitStatePath.isEmpty())
    {
        if (++cockpitStateTick >= 3)
        {
            cockpitStateTick = 0;
            writeCockpitState();
        }
    }
}

void PluginForgeEditor::writeCockpitState()
{
    // Self-protecting: the timer gates on cockpitEnabled + a non-empty path, but
    // a direct call must not write to an empty path — juce::File("") resolves to
    // the current directory and replaceWithText would fail into it.
    if (!cockpitEnabled || cockpitStatePath.isEmpty())
        return;

    auto root = std::make_unique<juce::DynamicObject>();
    root->setProperty("status", statusTextForTest());
    root->setProperty("error", errorTextForTest());
    root->setProperty("controlStyle", controlStyleForTest());
    root->setProperty("styleButton", styleButtonTextForTest());
    root->setProperty("codeVisible", codeVisibleForTest());
    root->setProperty("codeReadOnly", codeIsReadOnlyForTest());
    root->setProperty("keyboardPlayable", keyboardPlayableForTest());
    root->setProperty("outputLevel", displayLevel);
    root->setProperty("outputMuted", processor.isOutputMuted());
    root->setProperty("isInstrument", processor.isInstrumentForTest());
    root->setProperty("sourceChars", processor.currentSource().length());
    root->setProperty("windowWidth", getWidth());
    root->setProperty("windowHeight", getHeight());

    juce::Array<juce::var> controls;
    const int n = gridControlCountForTest();
    for (int i = 0; i < n; ++i)
    {
        auto control = std::make_unique<juce::DynamicObject>();
        control->setProperty("index", i);
        control->setProperty("label", gridControlLabelForTest(i));
        control->setProperty("group", gridControlGroupForTest(i));
        control->setProperty("value", gridControlValueForTest(i));
        control->setProperty("text", gridControlTextForTest(i));
        control->setProperty("kind", static_cast<int>(gridControlKindForTest(i)));
        controls.add(juce::var(control.release()));
    }
    root->setProperty("controls", controls);

    const auto json = juce::JSON::toString(juce::var(root.release()), true);
    juce::File(cockpitStatePath).replaceWithText(json, false, false, "\n");
}

bool PluginForgeEditor::keyStateChanged(bool isKeyDown)
{
    // A TextEditor swallows this walk only for KEY-DOWN transitions
    // (juce_TextEditor.cpp:2189-2205: "if (! isKeyDown) return false;" is the
    // first line of its own override) -- key-UP always propagates past it
    // while it holds focus. But MidiKeyboardComponent::keyStateChanged
    // ignores its own isKeyDown parameter entirely and re-polls EVERY mapped
    // key's live isCurrentlyDown() state on each call
    // (juce_MidiKeyboardComponent.cpp:254-283), firing noteOn/noteOff for
    // whichever ones changed relative to its own bookkeeping. So a key-up
    // from releasing one letter while typing in the prompt box can catch
    // ANOTHER letter the user is still physically holding (ordinary
    // fast-typing rollover) that was never registered as down -- its own
    // key-down was swallowed -- and fire a spurious noteOn for it. Guard
    // explicitly rather than relying on TextEditor's asymmetric return
    // value: skip forwarding entirely while a TextEditor -- the prompt box
    // or the sample-search query box, both juce::TextEditor -- holds focus.
    // A note legitimately held before focus moved to a text box is not left
    // permanently stuck by this: MidiKeyboardComponent's own poll (not this
    // override) is what notices a physical key is no longer down, and that
    // poll still runs on the next keyStateChanged call this editor forwards
    // once focus moves away from the text box.
    if (isTextEditorFocusTarget(juce::Component::getCurrentlyFocusedComponent()))
        return false;
    return keyboardPanel.routeKeyStateChanged(isKeyDown);
}

bool PluginForgeEditor::keyPressed(const juce::KeyPress& key)
{
    // Ctrl+Shift+C toggles the read-only code view (C6). A one-shot
    // press/release chord -- juce::Component::keyPressed, a DIFFERENT virtual
    // from keyStateChanged above (continuous held-state polling, what C4's
    // seam answers). They serve different purposes and are deliberately not
    // unified into one override.
    //
    // Fires even while the prompt box holds focus. Verified against primary
    // source, not assumed: juce::TextEditor overrides keyPressed too
    // (juce_TextEditor.cpp:2141), but for Ctrl+Shift+C it consumes nothing --
    // TextEditorKeyMapper::invokeKeyFunction (juce_TextEditorKeyMapper.h:38-
    // 107) only matches 'c' against ModifierKeys::commandModifier (plain
    // Ctrl+C, for copy) via KeyPress's exact-modifier-set equality, never
    // commandModifier|shiftModifier; and TextEditor::keyPressed's own
    // fallback only inserts a character when getTextCharacter() is printable
    // (juce_TextEditor.cpp:2170), which a Ctrl-held key is not. So
    // TextEditor::keyPressed returns false for this chord, and JUCE's own
    // dispatch walk -- ComponentPeer::handleKeyPress climbing
    // getParentComponent() on a false return, juce_ComponentPeer.cpp:185-189,
    // the same walk C4's comment cites for keyStateChanged -- reaches this
    // override without this editor needing to compete with typing.
    // Escape is different: a TextEditor keeps it (juce_TextEditor.cpp:2166), so each
    // text box passes it on through closeSheetOnEscape().
    if (key == juce::KeyPress('c', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::shiftModifier, 0))
    {
        setCodeViewVisible(! codeEditorPanel.isVisible());
        return true;
    }
    if (key == juce::KeyPress::escapeKey && reportPanel.isVisible())
    {
        setReportVisible(false);
        return true;
    }
    if (key == juce::KeyPress::escapeKey && codeEditorPanel.isVisible())
    {
        setCodeViewVisible(false);
        return true;
    }
    return false;
}

void PluginForgeEditor::paint(juce::Graphics& g)
{
    g.fillAll(Theme::background);

    // resolveThemeFont, not Theme::Type::*() directly: see ForgeLookAndFeel.h for
    // why a name-based Font never reaches the embedded faces on its own.
    const auto hairline = [&g, w = getWidth()](int y)
    {
        g.setColour(Theme::hairline);
        g.fillRect(0, y, w, 1);
    };
    hairline(chrome.titleH - 1);

    // Product name, then the name derived from this patch (ADR-029 section 5).
    auto title = titleTextBounds;
    const auto wordmark = resolveThemeFont(*this, Theme::Type::title());
    g.setFont(wordmark);
    g.setColour(Theme::textPrimary);
    g.drawText("Incant", title.removeFromLeft(wordmark.getStringWidth("Incant") + 12),
               juce::Justification::centredLeft, false);

    const bool havePatch = processor.currentSource().isNotEmpty();
    if (havePatch)
    {
        g.setColour(Theme::hairline);
        g.fillRect(title.getX(), title.getY() + 4, 1, title.getHeight() - 8);
        title.removeFromLeft(12);
        g.setColour(Theme::textPrimary);
        g.setFont(resolveThemeFont(*this, Theme::Type::heading()));
        g.drawText(paramGridPanel.getGeneratedTitle().toUpperCase(), title,
                   juce::Justification::centredLeft, true);
    }
    else
    {
        g.setColour(Theme::textSecondary);
        g.setFont(resolveThemeFont(*this, Theme::Type::heading()));
        g.drawText("Describe a sound below and press Generate", paramGridPanel.getBounds(),
                   juce::Justification::centred, true);
    }

    // The prompt bar's background. The panel itself stays transparent so the meter
    // painted here shows through its status line.
    const auto bar = promptPanel.getBounds();
    g.setColour(Theme::surface);
    g.fillRect(bar);
    hairline(bar.getY());

    // Output level (post-DSP peak). A square-root curve keeps quiet material
    // visible; anything above 0 dBFS pins the meter. The last 6 dB are amber.
    const auto track = meterBounds.toFloat();
    const float corner = track.getHeight() * 0.5f;
    g.setColour(Theme::hairline);
    g.fillRoundedRectangle(track, corner);

    const auto frac = juce::jlimit(0.0f, 1.0f, std::pow(displayLevel, 0.5f));
    if (frac > 0.001f)
    {
        const auto filled = track.withWidth(track.getWidth() * frac);
        g.setColour(Theme::meter);
        g.fillRoundedRectangle(filled, corner);
        juce::Graphics::ScopedSaveState clip(g);
        if (g.reduceClipRegion(track.withTrimmedLeft(track.getWidth() * 0.708f).toNearestInt()))
        {
            g.setColour(Theme::progress);
            g.fillRoundedRectangle(filled, corner);
        }
    }
}

void PluginForgeEditor::resized()
{
    const auto& c = chrome;
    auto area = getLocalBounds();

    // Title bar. The buttons keep their width and the title gives way.
    auto title = area.removeFromTop(c.titleH).reduced(c.padX, c.padY);
    codeToggle.setBounds(title.removeFromRight(56));
    title.removeFromRight(6);
    reportToggle.setBounds(title.removeFromRight(64));
    title.removeFromRight(6);
    samplesToggle.setBounds(title.removeFromRight(72));
    title.removeFromRight(12);
    for (auto i = styleButtons.size(); i-- > 0;)
        styleButtons[i].setBounds(title.removeFromRight(60));
    title.removeFromRight(12);
    titleTextBounds = title;

    // The width first: the prompt has to wrap to it before its height is known.
    promptPanel.setSize(area.getWidth(), promptPanel.getHeight());
    promptPanel.setBounds(area.removeFromBottom(promptPanel.preferredHeight()));
    meterBounds = promptPanel.meterSlot() + promptPanel.getPosition();

    const auto aboveTheBar = area;

    // The knobs' inset, and what separates the lowest band from the prompt bar.
    area = area.reduced(c.padX, c.padY);

    const auto placeBand = [&area, &c](juce::Component& panel, int height)
    {
        if (! panel.isVisible())
            return;
        panel.setBounds(area.removeFromBottom(height));
        area.removeFromBottom(c.padY);
    };

    // The keyboard exists only for a patch with a voice contract, the same test
    // updateWindowSizeForParams() makes.
    keyboardPanel.setVisible(processor.isInstrumentForTest());
    placeBand(compareStrip,        c.compareH);
    placeBand(keyboardPanel,       c.keyboardH);
    placeBand(sampleBrowserPanel,  c.samplesH);
    placeBand(recommendationPanel, c.recommendationH);

    paramGridPanel.setBounds(area);

    // Over the knobs, so opening it moves nothing. The plan, the samples and the
    // keyboard stay in reach, unless the window is too short to show both.
    if (codeEditorPanel.isVisible())
    {
        const bool bands = compareStrip.isVisible() || keyboardPanel.isVisible() || sampleBrowserPanel.isVisible() || recommendationPanel.isVisible();
        const auto knobs = aboveTheBar.withBottom(bands ? area.getBottom() : aboveTheBar.getBottom());
        codeEditorPanel.placeIn(knobs.getHeight() >= CodeEditorPanel::kMinH ? knobs : aboveTheBar);
    }
    reportPanel.setBounds(aboveTheBar);
}

std::vector<std::pair<juce::String, juce::Rectangle<int>>> PluginForgeEditor::bandsForTest() const
{
    std::vector<std::pair<juce::String, juce::Rectangle<int>>> out;
    const auto add = [&out](const char* name, const juce::Component& comp)
    {
        if (comp.isVisible()) out.push_back({ name, comp.getBounds() });
    };
    out.push_back({ "title", titleTextBounds });
    for (const auto& b : styleButtons) add("style button", b);
    add("samples button", samplesToggle);
    add("report button", reportToggle);
    add("code button", codeToggle);
    add("knobs", paramGridPanel);
    add("plan", recommendationPanel);
    add("samples", sampleBrowserPanel);
    add("keyboard", keyboardPanel);
    add("compare", compareStrip);
    for (const auto& [name, r] : promptPanel.partsForTest())
        out.push_back({ name, r + promptPanel.getPosition() });
    out.push_back({ "meter", meterBounds });
    return out;
}
