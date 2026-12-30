#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include "PluginProcessor.h"
#include "PromptPanel.h"
#include "RecommendationPanel.h"
#include "CodeEditorPanel.h"
#include "ParamGridPanel.h"
#include "KeyboardPanel.h"
#include "SampleBrowserPanel.h"
#include "CompareStrip.h"
#include "ReportPanel.h"
#include "ForgeLookAndFeel.h"
#include "GeneratedFaceLookAndFeel.h"
#include <array>
#include <utility>
#include <vector>

// ── PluginForgeEditor ───────────────────────────────────────────────────────
// Thin top-level shell. It owns the window, the title + output level meter, and
// three child panels — PromptPanel, CodeEditorPanel (read-only Faust view) and
// ParamGridPanel — and wires the processor's compile callbacks to the panels. All
// prompt/LLM behaviour lives in PromptPanel; all knob behaviour in ParamGridPanel.
// This split was ZERO-behaviour-change vs. the pre-split monolith.
//
// (The board this was carved against, docs/FLEET.md, has since been deleted; the
// lane names S1/S2/S3 in the comments below are historical. `git log` has it.)
//
// Window sizing / top-level resized() belongs to this shell, and the code panel's
// band is part of the Chrome budget below rather than negotiated per-panel.
class PluginForgeEditor : public juce::AudioProcessorEditor,
                          public juce::FileDragAndDropTarget,
                          private juce::Timer
{
public:
    explicit PluginForgeEditor(PluginForgeProcessor&);

    // An audio file dropped anywhere goes to the sample browser, shown or not.
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;
    ~PluginForgeEditor() override;

    void paint(juce::Graphics&) override;
    void resized() override;

    // ADR-035 Step 3. Attach a GeneratedFaceLookAndFeel built from `theme` to
    // `paramGridPanel` only, so that panel wears the generated plugin's palette
    // while the shell keeps Ember Console. `theme == UiIr::Theme{}` (the
    // untouched Ember default, which is all deriveLayoutFromGroups() produces
    // until the ui_face producer is wired) detaches instead — the panel falls
    // back to the shell's `lnf`. Called from the compile-success callback right
    // after paramGridPanel.applyUiIr(); safe to call repeatedly (it detaches
    // before it rebuilds).
    void applyGeneratedFace(const UiIr::Theme& theme);

    // Computer-keyboard (QWERTY) routing seam, added 2026-08-12. See
    // KeyboardPanel::routeKeyStateChanged() for why this exists: the piano is
    // a sibling of every other panel here, not their ancestor, so it never
    // received key-state events from JUCE's own dispatch unless it already
    // held keyboard focus. This override makes the editor an ancestor the
    // walk passes through for any focused DESCENDANT of the editor (a
    // toolbar button, e.g.) and forwards to the piano from there.
    //
    // CORRECTED 2026-08-13 -- this comment used to claim the override was
    // also reached when "nothing has explicit focus", citing
    // getTargetForKeyPress's fallback to "the top-level component"
    // (juce_ComponentPeer.cpp:164-175). Read again against that source: the
    // fallback is the PEER's top-level component (StandaloneFilterWindow in
    // the Standalone), which is an ANCESTOR of this editor, not this editor
    // itself -- and the walk only ever goes upward. So with truly nothing
    // focused, the walk starts ABOVE this override and never reaches it.
    // What actually made "click the piano first" work before this session's
    // focusForPlaying() addition was ordinary focus landing on SOME
    // descendant of the editor after window activation, not a "nothing
    // focused" fallback that never existed. See PluginEditor.cpp's
    // implementation for the current, fuller story, including the
    // TextEditor key-up asymmetry guard added the same day.
    bool keyStateChanged(bool isKeyDown) override;

    // The predicate keyStateChanged() uses to decide whether to suppress
    // forwarding to the piano (see that method's implementation comment for
    // the full "key-up leaks past a focused TextEditor" reasoning). Exposed
    // as a static, pure function of an explicit argument -- rather than
    // reading juce::Component::getCurrentlyFocusedComponent() internally --
    // specifically so a test can supply a real (but off-screen) TextEditor
    // directly: EditorSessionTest.cpp's harness never calls addToDesktop(),
    // so JUCE's real focus system (which requires a peer,
    // Component::isShowing()) cannot be exercised end-to-end here, the same
    // limitation STATUS.md's Broken #1 already names for a physical keypress.
    // This at least lets the LOGIC (which widget kinds get suppressed) be
    // checked directly, even though the one-line wiring that feeds it the
    // real focused component in production is not re-verified by that.
    static bool isTextEditorFocusTarget(juce::Component* focused)
    {
        return dynamic_cast<juce::TextEditor*>(focused) != nullptr;
    }

    // Ctrl+Shift+C toggles the read-only code view (C6). A DIFFERENT JUCE
    // virtual from keyStateChanged above -- this is a one-shot press/release
    // chord, not continuous held-state polling, and they are deliberately not
    // unified into one override; see PluginEditor.cpp's keyPressed() for the
    // full reasoning and the primary-source citations for why this still
    // fires while the prompt box holds focus.
    bool keyPressed(const juce::KeyPress& key) override;

    // ── Test-only surface (host/tests/EditorSessionTest.cpp) ────────────────
    // Forwarders, not accessors to the panels themselves: a test that could reach
    // `promptPanel` could also reach past what it is asserting, and the panels'
    // privacy is load-bearing (the shell owns the layout contract, the panels own
    // their widgets). Everything here is one line and message-thread only.
    //
    // These exist because nothing had ever constructed this class. PluginForgeEditor,
    // ParamGridPanel and the meter/mute edge-detect below had zero coverage;
    // PromptPanelThreadingTest drives the PANEL, never the editor that owns it.
    void         submitPromptForTest(const juce::String& text);
    void         requestRecommendationForTest(const juce::String& text)
                     { promptPanel.requestRecommendationForTest(text); }
    void         clickGenerateButtonForTest(const juce::String& text)
                     { promptPanel.clickGenerateButtonForTest(text); }
    bool         recommendationVisibleForTest() const { return recommendationPanel.isVisible(); }
    bool         recommendationStaleForTest() const { return recommendationPanel.isStale(); }
    CompareStrip& compareForTest() { return compareStrip; }
    ReportPanel&  reportForTest() { return reportPanel; }
    void          clickReportForTest() { reportToggle.triggerClick(); }
    void offerSecondVersionForTest(const juce::var& first, const juce::var& second) { offerSecondVersion(first, second); }
    void uiFaceResultForTest(const juce::String& code, const juce::var& response);
    juce::String recommendationTitleForTest() const { return recommendationPanel.titleForTest(); }
    int          recommendationModuleCountForTest() const { return recommendationPanel.moduleCountForTest(); }
    int          recommendationControlCountForTest() const { return recommendationPanel.controlCountForTest(); }
    void         clickRecommendationGenerateForTest() { recommendationPanel.clickGenerateForTest(); }
    void         clickRecommendationRetryForTest() { recommendationPanel.clickRetryForTest(); }
    void         clickRecommendationDirectForTest() { recommendationPanel.clickDirectForTest(); }
    bool         recommendationDirectVisibleForTest() const
                     { return recommendationPanel.directVisibleForTest(); }
    bool         recommendationGenerateEnabledForTest() const
                     { return recommendationPanel.generateEnabledForTest(); }
    void         setRecommendationModulePurposeForTest(int index, const juce::String& text)
                     { recommendationPanel.setModulePurposeForTest(index, text); }
    juce::String recommendationValidationErrorForTest() const
                     { return recommendationPanel.validationErrorForTest(); }
    juce::String statusTextForTest() const;
    juce::String errorTextForTest() const;
    int          gridControlCountForTest() const;
    int          gridRefreshCountForTest() const;
    ParamGridPanel::WidgetKind gridControlKindForTest(int i) const;
    juce::String gridControlLabelForTest(int i) const;
    juce::Rectangle<int> gridControlBoundsForTest(int i) const { return paramGridPanel.controlBoundsForTest(i); }
    juce::String gridControlGroupForTest(int i) const;
    juce::String gridControlStyleForTest(int i) const;
    juce::String gridControlOrientationForTest(int i) const;
    double       gridControlValueForTest(int i) const;
    juce::String gridControlTextForTest(int i) const;
    // A3d fix: the colour a live grid widget itself resolves for `colourId` --
    // see ParamGridPanel::controlWidgetColourForTest's own header comment for
    // why this is a different, and stricter, question than
    // gridFaceColourForTest() below asks.
    juce::Colour gridControlWidgetColourForTest(int i, int colourId) const;
    // A3c: the ACTUAL typeface name a control's name label resolves to.
    juce::String gridControlLabelFontNameForTest(int i) const;
    // ADR-038 F2: which chip a ChipRow control currently has lit, and a way
    // to simulate pressing one without a real mouse event.
    int          gridChipSelectedIndexForTest(int i) const;
    void         clickGridChipForTest(int i, int chipIndex) const;
    // T1 (ADR-022 Track 1.2): the sectioned layout applyUiIr() is currently
    // holding, if any. Forwarded rather than exposing paramGridPanel itself,
    // same rule as every accessor above.
    const std::vector<UiIr::Section>& gridActiveSectionsForTest() const
    {
        return paramGridPanel.activeSectionsForTest();
    }
    // ADR-029 §4: the component descriptor applyUiIr() last received. Same
    // forwarding rule as every accessor here.
    UiIr::Components gridActiveComponentsForTest() const
    {
        return paramGridPanel.activeComponentsForTest();
    }
    // T7 (ADR-022 §3): the per-generation accent the current compile derived.
    // Same forwarding rule as every accessor here.
    juce::Colour gridPaletteForTest() const
    {
        return paramGridPanel.currentPaletteForTest();
    }
    // ADR-035 Step 3: whether a GeneratedFaceLookAndFeel is currently attached
    // to paramGridPanel (false = the panel is on the shell's `lnf`).
    bool gridFaceActiveForTest() const { return faceLnf != nullptr; }
    // The colour paramGridPanel's LookAndFeel resolves for `colourId` vs. the
    // colour the shell's own LookAndFeel resolves for the same id. A themed
    // face makes these differ; no face makes them identical. Reads the live
    // parent-chain LookAndFeel, not a recomputation, so it cannot pass by
    // agreeing with the face's construction by accident.
    juce::Colour gridFaceColourForTest(int colourId) const
    {
        return paramGridPanel.getLookAndFeel().findColour(colourId);
    }
    juce::Colour shellColourForTest(int colourId) const
    {
        return lnf.findColour(colourId);
    }
    // ADR-029 §5: the generated title for the current compile, same forwarding
    // rule as every accessor here. Also what paint() itself draws -- not a
    // test-only recomputation, so this cannot pass by agreeing with paint()
    // by construction while both are wrong.
    juce::String gridTitleForTest() const
    {
        return paramGridPanel.getGeneratedTitle();
    }
    // T3.4: TooltipWindow::getTipFor() gates on WindowingHelpers::
    // isForegroundOrEmbeddedProcess() (juce_TooltipWindow.cpp:154), which this
    // headless harness cannot satisfy -- the same category of limitation
    // STATUS.md's Broken #1 already names for a real keypress. What IS
    // deterministic and headless: TooltipWindow's constructor calls
    // parentComp->addChildComponent(this) when given a non-null parent
    // (juce_TooltipWindow.cpp:37-38), so correct parenting is checkable
    // without any mouse/window-manager simulation. This is the fact that was
    // false before this track (no TooltipWindow existed in host/ at all).
    bool tooltipWindowParentedForTest() const
    {
        return tooltipWindow.getParentComponent() == this;
    }
    // T5: proves setStatusText's contract on the sample-browser status line --
    // the visible (possibly ellipsized) text and the tooltip (the full string,
    // now readable on hover) must always match.
    juce::String sampleBrowserStatusTextForTest() const
    {
        return sampleBrowserPanel.statusTextForTest();
    }
    juce::String sampleBrowserStatusTooltipForTest()
    {
        return sampleBrowserPanel.statusTooltipForTest();
    }
    // Drives the 30Hz meter/mute tick directly. The Timer fires on wall-clock, so a
    // test that waited for it would be timing-dependent; this makes the edge-detect
    // in timerCallback() observable without a sleep.
    void         pumpMeterTickForTest() { timerCallback(); }
    // The Fresh/Refine toggle, driven and read without a click. PromptPanel's
    // refineToggle became a 3-mode ComboBox (New=1/Add=2/Redo=3); these forwarders
    // keep the old boolean surface EditorSessionTest.cpp already depends on:
    // "on" is the closest equivalent of the old Refine-ON behavior — "Add" sends
    // the prior source, same as the toggle used to.
    void         setRefineForTest(bool on) { promptPanel.setRefineForTest(on ? 2 : 1); }
    bool         refineEnabledForTest() const { return promptPanel.refineModeForTest() != 1; }
    // The full 3-mode surface, for scenarios that need mode 3 (Redo) or to
    // assert the exact selection -- deliberately a DIFFERENT name from
    // setRefineForTest, not an int overload of it: setRefineForTest(1) and
    // setRefineForTest(true) would then mean opposite things (New vs Add) and
    // both would silently compile via bool->int promotion.
    void         setRefineModeForTest(int id) { promptPanel.setRefineForTest(id); }
    int          refineModeForTest() const { return promptPanel.refineModeForTest(); }
    // Whether Add/Redo are currently selectable in the real UI (as opposed to
    // reachable only via setRefineModeForTest, which bypasses isItemEnabled the
    // same way a test-only accessor is allowed to).
    bool         refineModeAvailableForTest() const { return promptPanel.refineModeAvailableForTest(); }
    // True when the LAST generation was refused in surgical (Add) mode because
    // the prior source overflowed the token budget (generate.py's
    // prior_source_refused, PromptPanel's failure-branch handling).
    bool         priorSourceRefusedForTest() const { return promptPanel.priorSourceRefusedForTest(); }
    // The kind selector (generation target) and the prior-source-dropped warning
    // flag (generate.py:381-386), driven and read without a click.
    juce::String kindForTest() const { return promptPanel.kindForTest(); }
    void         setKindForTest(const juce::String& kind) { promptPanel.setKindForTest(kind); }
    juce::String familyForTest() const { return promptPanel.familyForTest(); }
    void         setFamilyForTest(const juce::String& family) { promptPanel.setFamilyForTest(family); }
    juce::String familyHintForTest() const { return promptPanel.familyHintForTest(); }
    bool         priorSourceDroppedForTest() const { return promptPanel.priorSourceDroppedForTest(); }
    // ADR-032 v1 items 2 & 7: the provider/model picker and the resolved-runtime tag.
    juce::String pickerProviderForTest() const { return promptPanel.providerForTest(); }
    void         setPickerProviderForTest(const juce::String& id) { promptPanel.setProviderForTest(id); }
    juce::String pickerModelForTest() const { return promptPanel.modelForTest(); }
    void         setPickerModelForTest(const juce::String& m) { promptPanel.setModelForTest(m); }
    juce::String runtimeSourceForTest() const { return promptPanel.generateScriptSourceForTest(); }
    juce::String interpreterSourceForTest() const { return promptPanel.pythonExeSourceForTest(); }
    juce::String interpreterForTest() const { return promptPanel.pythonExeForTest(); }
    void         setRuntimePathsForTest(const juce::String& script, const juce::String& python)
                     { promptPanel.setRuntimePathsForTest(script, python); }
    // Dev-cockpit state export — OFF by default. Nothing is written anywhere
    // until a caller (the Standalone app or the /cockpit skill) opts in via
    // setCockpitStatePath(path), which sets the path AND arms the 30Hz timer
    // export. No test currently drives this; the accessors are the seam the
    // cockpit uses to enable it, not an EditorSessionTest feature.
    void         setCockpitStatePath(const juce::String& path)
    {
        cockpitStatePath = path;
        cockpitEnabled  = !path.isEmpty();
    }
    juce::String cockpitStatePathForTest() const { return cockpitStatePath; }
    bool         cockpitEnabledForTest() const   { return cockpitEnabled; }
    // The code-view disclosure, and what the view is actually showing.
    // The style the PANEL is actually rendering, not the one the processor
    // stored — so a test can wait for the callAsync hop to have landed rather
    // than sleeping, and can catch the two drifting apart.
    juce::String controlStyleForTest() const
    {
        return ParamGridPanel::controlStyleName(paramGridPanel.controlStyle());
    }
    // The highlighted style button's text, or "" unless exactly one is lit.
    juce::String styleButtonTextForTest() const
    {
        juce::String lit;
        for (const auto& b : styleButtons)
            if (b.getToggleState())
            {
                if (lit.isNotEmpty()) return {};
                lit = b.getButtonText();
            }
        return lit;
    }
    void clickStyleButtonForTest(int i) { styleButtons[static_cast<size_t>(i)].onClick(); }
    void clickSamplesButtonForTest() { samplesToggle.onClick(); }
    void clickCodeButtonForTest()    { codeToggle.onClick(); }
    void clickOptionsButtonForTest() { promptPanel.clickOptionsButtonForTest(); }
    juce::String optionsButtonTextForTest() const { return promptPanel.optionsButtonTextForTest(); }
    void setGenerationModeForTest(int id) { promptPanel.setRefineForTest(id); }
    // The buttons that a screen reader should hear as on or off.
    int  switchButtonsForTest() const
    {
        int n = codeToggle.isToggleable() + samplesToggle.isToggleable() + reportToggle.isToggleable()
              + promptPanel.optionsToggleableForTest();
        for (const auto& b : styleButtons) n += b.isToggleable();
        return n;
    }

    // Every visible child's bounds, plus the meter's and the title text's.
    std::vector<std::pair<juce::String, juce::Rectangle<int>>> bandsForTest() const;
    void setOptionsOpenForTest(bool on)  { promptPanel.setOptionsOpen(on); }
    void setMeterLevelForTest(float level) { displayLevel = level; }
    int  gridContentHeightForTest() const { return paramGridPanel.preferredContentHeight(); }
    int  gridColumnsForTest() const      { return paramGridPanel.columnsForTest(); }
    bool samplesVisibleForTest() const   { return sampleBrowserPanel.isVisible(); }

    void         setCodeVisibleForTest(bool on) { setCodeViewVisible(on); }
    bool         codeVisibleForTest() const { return codeEditorPanel.isVisible(); }
    juce::String codeTextForTest() const { return codeEditorPanel.displayedSourceForTest(); }
    bool         codeIsReadOnlyForTest() const { return codeEditorPanel.isReadOnlyForTest(); }
    // 1-based Faust line number the last Faust compile error highlighted, or 0
    // if nothing has been highlighted yet (C6).
    int          codeHighlightedLineForTest() const { return codeEditorPanel.highlightedLineForTest(); }
    juce::Rectangle<int> sheetBoundsForTest() const
        { return codeEditorPanel.isVisible() ? codeEditorPanel.getBounds() : juce::Rectangle<int>(); }
    juce::Rectangle<int> promptBarBoundsForTest() const { return promptPanel.getBounds(); }
    CodeEditorPanel& sheetForTest() { return codeEditorPanel; }
    int  gridChildIndexForTest() const { return getIndexOfChildComponent(&paramGridPanel); }
    bool codeButtonLitForTest() const { return codeToggle.getToggleState(); }
    juce::TextEditor& promptBoxForTest() { return promptPanel.promptBoxForTest(); }
    void         clickSheetCloseForTest() { codeEditorPanel.clickCloseForTest(); }
    // T5: the copy affordance -- click it headlessly, read the transient
    // "Copied!" confirmation back.
    void         clickCodeCopyButtonForTest() { codeEditorPanel.clickCopyButtonForTest(); }
    juce::String codeCopyButtonTextForTest() const { return codeEditorPanel.copyButtonTextForTest(); }

    // Number of entries in the in-session prompt history (C6) -- what the
    // persisted-state round trip and the cycling scenario both check.
    int          promptHistoryCountForTest() const { return promptPanel.historyCountForTest(); }
    juce::String promptTextForTest() const { return promptPanel.promptTextForTest(); }
    void         setPromptTextForTest(const juce::String& text) { promptPanel.setPromptTextForTest(text); }
    void         recallPromptHistoryForTest() { promptPanel.recallHistoryForTest(); }

    // ── On-screen / computer keyboard (host/Source/KeyboardPanel.*) ─────────
    // Forwarders, same rationale as the grid accessors above: the panel stays
    // private, these are message-thread-only one-liners. noteOnForTest/
    // noteOffForTest drive KeyboardPanel's OWN juce::MidiKeyboardState::
    // Listener callback -- the same one a click or a mapped computer-keypress
    // reaches -- not PluginForgeProcessor::pushKeyboardNote or NoteRing
    // directly. See KeyboardPanel.h for why that distinction matters.
    void keyboardNoteOnForTest(int note, float velocity)  { keyboardPanel.noteOnForTest(note, velocity); }
    void keyboardNoteOffForTest(int note)                 { keyboardPanel.noteOffForTest(note); }
    bool keyboardPlayableForTest() const                  { return keyboardPanel.isPlayableForTest(); }
    // Widget-level readback -- see KeyboardPanel.h's comment on why this is
    // distinct from (and the thing that actually caught) the flag above.
    bool keyboardEnabledForTest() const           { return keyboardPanel.keyboardEnabledForTest(); }
    float keyboardAlphaForTest() const            { return keyboardPanel.keyboardAlphaForTest(); }
    bool keyboardDisabledLabelVisibleForTest() const { return keyboardPanel.disabledLabelVisibleForTest(); }
    // How many times focusForPlaying() has been called -- see
    // KeyboardPanel.h's comment on what this proves (the shell-level wiring)
    // versus what it cannot (a headless harness has no peer, so
    // grabKeyboardFocus() cannot be observed to actually move focus here).
    int keyboardFocusForPlayingCallCountForTest() const
    {
        return keyboardPanel.focusForPlayingCallCountForTest();
    }
    // How many times keyStateChanged() (above) has forwarded into
    // KeyboardPanel. Proves the SHELL-LEVEL routing this session added --
    // that the editor asks the keyboard on every key transition regardless of
    // focus -- not that a real physical keypress reaches this call; that hop
    // is juce::KeyPress::isCurrentlyDown() reading actual OS/compositor
    // state, untestable without a synthetic-input tool this machine doesn't
    // have (STATUS.md Broken #1).
    int  keyboardRouteCallCountForTest() const            { return keyboardPanel.routeKeyStateChangedCallCountForTest(); }

    // Octave controls (C5), same forwarder rationale as the block above:
    // shiftOctave() is production code (the [<]/[>] buttons' onClick calls it
    // directly), not a test-only duplicate -- these just reach through the
    // private panel the same way keyboardNoteOnForTest() etc. already do.
    int  keyboardOctaveForTest() const             { return keyboardPanel.currentOctaveForTest(); }
    int  keyboardAvailableLowForTest() const       { return keyboardPanel.availableRangeLowForTest(); }
    int  keyboardAvailableHighForTest() const      { return keyboardPanel.availableRangeHighForTest(); }
    void shiftKeyboardOctaveForTest(int delta)     { keyboardPanel.shiftOctave(delta); }

private:
    // 30Hz UI tick: pulls processor.outputLevel (relaxed atomic, written on the
    // audio thread) into displayLevel with instant attack / exponential decay,
    // and repaints only the meter strip.
    void timerCallback() override;

    // After a compile remaps the params, grow/shrink the window to the grid's row
    // count (docs/ui_design_plan.md §3 "dynamic window height"). Clamped so the
    // window never violates setResizeLimits; past the cap the grid Viewport scrolls.
    void updateWindowSizeForParams();
    int  windowHeightForContent() const;
    int  tallestWindow() const;
    void showBand(juce::Component& band, int height, bool shouldBeVisible);

    // A compile ended: `load` is its number, see loadFaustCode().
    void patchWentLive(const FaustEngine::ParamList& params, int load);
    void patchFailed(const juce::String& error, const juce::String& attemptedSource, int load);
    // The last one that ended while no window was open, if any (PF-083).
    // `atOpen` is the load whose patch the constructor showed.
    void catchUp(int atOpen);

    // PF-082: build the knob grid and attach the generated face from a
    // ParamList, the shared core of what the compile-success callback has
    // always done. Factored out so the editor CONSTRUCTOR can call the same
    // sequence over a snapshot the processor already holds, when it is built
    // over an already-live processor (a window reopen, not a fresh compile --
    // see processor.lastPublishedParamsForReplay()'s header comment). Returns
    // the layout that was derived/applied, which the constructor needs to
    // decide whether a ui_face request would be worth making (it is not, on a
    // reopen: PluginForgeEditor has nothing to offer requestUiFace() that is
    // different from what onFaustCompileSuccess already offered this exact
    // source, and firing it again would duplicate a quota-spending request
    // CodeEditorPanel/PromptPanel never needed because they do not call this).
    //
    // Deliberately does NOT touch codeEditorPanel, promptPanel's refine modes,
    // or requestUiFace() -- those already self-seed from the processor in
    // their own constructors (see PromptPanel.h's comment on exactly this
    // hazard) and are out of scope for the grid/face lifetime bug this fixes.
    struct FaceRebuildResult
    {
        UiIr::Layout layout;
        // True iff `layout` is the ADR-035 A5 CACHED face (restored from the
        // state blob for this exact source), false if it is the fresh
        // ParamGridPanel::deriveLayoutFromGroups() derivation. The
        // compile-success callback uses this to decide whether a ui_face
        // request is still worth making; the constructor-replay path uses it
        // for nothing but completeness (a reopen never requests a face).
        bool usedCachedFace = false;
        // The Components half of the FRESH derivation (not `layout` -- that
        // may be the cached face instead). The compile-success callback needs
        // this verbatim for lastDerivedComponentsForUiFace regardless of which
        // branch `layout` took, same as the pre-PF-082 code read
        // derivedLayout.components unconditionally.
        UiIr::Components derivedComponents;
    };
    FaceRebuildResult rebuildGridAndFace(const FaustEngine::ParamList& params, bool ofProject = true);

    // The user opened or closed the sheet with the code in it.
    void setCodeViewVisible(bool shouldBeVisible);
    // The prompt panel's error changed. Opens the sheet for one, tidies up after it.
    void showCurrentError();
    void closeSheetOnEscape(juce::Component& root);
    void showSheet(bool shouldBeVisible);
    bool openedByError = false;

    // ── Layout budget (ADR-036 2a, the command bar) ──────────────────────────
    // Top to bottom: title bar, knobs, then any of plan / samples /
    // keyboard that is showing, then the prompt bar. Every band spans the full
    // window, so nothing competes with the knobs for width.
    //
    // resized() and updateWindowSizeForParams() both read this struct, so the
    // window height cannot drift from what is laid out.
    struct Chrome
    {
        int titleH          = 44;
        int padX            = 14;   // left and right inset of every band
        int padY            = 8;    // above and below the knobs; gap under each band
        int recommendationH = 260;
        int samplesH        = 64;
        int keyboardH       = 72;
        int compareH        = 34;

        // A band plus the gap below it, or nothing when it is hidden.
        constexpr int band(int height, bool shown) const { return shown ? height + padY : 0; }
    };

    static constexpr int kDefaultWindowW = 900;
    static constexpr int kDefaultWindowH = 500;
    static constexpr int kMinWindowW     = 700;  // setResizeLimits minimum
    static constexpr int kMinWindowH     = 400;  // setResizeLimits minimum
    static constexpr int kMaxWindowH     = 1200; // setResizeLimits maximum
    static constexpr int kMaxGridRows    = 6;    // rows shown before the grid scrolls

    // The band budget in force. A single instance today; step 7 makes it per-mode.
    Chrome chrome;

    // What the title bar's buttons leave free. Set in resized(), painted in paint().
    juce::Rectangle<int> titleTextBounds;

    PluginForgeProcessor& processor;

    // Session 002 Part B, item B2. Declared BEFORE the child panels below so
    // that (in reverse-declaration-order C++ destruction) every panel that may
    // reference it through Component::getLookAndFeel()'s parent-chain lookup is
    // torn down first -- see ForgeLookAndFeel.h's header comment and
    // docs/sessions/002-handoff-README.md for why the ordering is load-bearing
    // (~LookAndFeel() asserts if anything still points at it).
    ForgeLookAndFeel lnf;

    // ADR-035 Step 3. The generated plugin's face, attached to `paramGridPanel`
    // only (never setDefaultLookAndFeel, same reason as `lnf`). A unique_ptr,
    // not a by-value member, because it is (re)built per compile from that
    // patch's UiIr::Theme and is absent when the theme is the Ember default.
    // Declared HERE — right after `lnf`, before every child panel below — for
    // the exact reason `lnf` is: reverse-declaration-order destruction tears
    // `paramGridPanel` down first, so its WeakReference<LookAndFeel>
    // (juce_Component.h:2571) is already released when this pointer's
    // destructor runs. applyGeneratedFace() also detaches the panel before
    // resetting this, and ~PluginForgeEditor detaches before anything unwinds.
    std::unique_ptr<GeneratedFaceLookAndFeel> faceLnf;

    // ADR-035 §5/A3b. The Components block (keyboard/sampleBrowser/meter) for
    // whichever compile most recently fired a ui_face request -- read back
    // when promptPanel.onUiFaceResult fires, since that callback is
    // persistent (set once in the constructor) and cannot itself capture a
    // per-compile value the way a per-request lambda could. Safe to read
    // unconditionally when the callback fires: a ui_face job in flight is
    // ALWAYS for the compile that most recently updated this field --
    // PromptPanel::requestUiFace()'s header comment is the proof (a real
    // generate/recommend job always preempts an in-flight ui_face job before
    // producing a newer compile, so an older callback can only ever arrive
    // for the compile whose components are still the ones sitting here).
    UiIr::Components lastDerivedComponentsForUiFace;

    // T5/T3.4: there was no juce::TooltipWindow anywhere in host/ -- confirmed by
    // grep before adding this -- so the two existing setTooltip() calls
    // (PromptPanel.cpp: familySelector, and the Add/Redo mode explainer) were
    // dead code that could never render. JUCE's own header is explicit about the
    // shape this takes in a plugin: "For audio plug-ins (which should not be
    // opening native windows) it is better to add a TooltipWindow as a member
    // variable to the editor and ensure that the editor is the parentComponent"
    // (juce_TooltipWindow.h:39-42) -- parenting it here, rather than passing
    // nullptr, keeps the popup attached to and scaled with this editor instead
    // of asking the OS for a native desktop window. Declared next to `lnf` for
    // the same reason: shell-owned infrastructure, not a visible child panel.
    juce::TooltipWindow tooltipWindow { this };

    // ── Child panels ─────────────────────────────────────────────────────────
    PromptPanel     promptPanel;
    RecommendationPanel recommendationPanel;
    CodeEditorPanel codeEditorPanel;
    ParamGridPanel  paramGridPanel;
    KeyboardPanel   keyboardPanel;
    SampleBrowserPanel sampleBrowserPanel;
    CompareStrip    compareStrip;
    ReportPanel     reportPanel;

    // ── Two versions of a patch (ADR-049) ────────────────────────────────────
    // The strip is up only while there are two to choose from. Any other patch going
    // live, from a new prompt or a project load, ends the comparison.
    void offerSecondVersion(const juce::var& first, const juce::var& second);
    void playVersion(int index);
    void endComparison();
    void matchLoudness();
    int  switchLoad = 0;   // the load that brings the picked version, see loadFaustCode()

    // The read-only Faust view. Off by default: the code is for the user who wants
    // it, and a no-code tool must not open on a wall of DSL.
    juce::TextButton codeToggle { "Code" };

    // The sample browser. Off by default, so the knobs get its space; dropping an
    // audio file anywhere on the window opens it.
    juce::TextButton samplesToggle { "Samples" };
    void setSamplesVisible(bool shouldBeVisible);

    juce::TextButton reportToggle { "Report" };
    void setReportVisible(bool shouldBeVisible);

    // How controls are drawn, one button per style in ControlStyle order. A view
    // choice, not a parameter: it never reaches the DSP
    // (PluginForgeProcessor::setUiStyle).
    std::array<juce::TextButton, 3> styleButtons;

    // Push a stored style name into the panel and light up its button.
    // Called from the processor's onUiStyleChanged and on construction, so a
    // reopened project and a second editor both come up in the chosen style.
    void applyControlStyle(const juce::String& styleName);

    // ── Level meter (shell-owned) ────────────────────────────────────────────
    juce::Rectangle<int> meterBounds;      // set in resized(), painted in paint()
    float displayLevel = 0.0f;             // message-thread only

    // Edge-detect for the output guard's latched mute, polled by timerCallback.
    // Stored so the status label is written only on a transition -- rewriting it
    // at 30Hz would stomp compile/error messages every frame.
    bool wasOutputMuted = false;           // message-thread only

    // Dev-cockpit mirror state. Written from the message-thread timer every third
    // tick (~10Hz), never from the audio thread — and only while ARMED: a
    // non-empty path set through setCockpitStatePath(). Default is OFF (empty
    // path, enabled=false), so tests and headless builds never write /tmp state
    // unless a caller opted in. Singleton path by design: the cockpit is a
    // development mirror for one running Standalone instance.
    juce::String cockpitStatePath;   // empty until setCockpitStatePath() arms it
    bool         cockpitEnabled = false;
    int          cockpitStateTick = 0;
    void writeCockpitState();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PluginForgeEditor)
};
