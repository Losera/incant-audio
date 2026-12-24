#include "CodeEditorPanel.h"
#include "Theme.h"
#include "ForgeLookAndFeel.h"   // resolveThemeFont -- see its header comment

CodeEditorPanel::CodeEditorPanel(PluginForgeProcessor& p)
    : processor(p)
{
    addAndMakeVisible(header);
    header.setJustificationType(juce::Justification::centredLeft);
    header.setBorderSize({});

    addAndMakeVisible(copyButton);
    copyButton.setTooltip("Copy the code, with the error if there is one");
    copyButton.onClick = [this] { copySource(); };

    addAndMakeVisible(closeButton);
    closeButton.onClick = [this] { if (onClose) onClose(); };

    addChildComponent(errorBox);
    errorBox.setTitle("What went wrong");
    errorBox.setMultiLine(true, true);
    errorBox.setReadOnly(true);
    errorBox.setCaretVisible(false);
    errorBox.setColour(juce::TextEditor::backgroundColourId, Theme::surfaceSunken);
    errorBox.setColour(juce::TextEditor::textColourId,       Theme::danger);

    addChildComponent(editor);
    // Phase 3a is the view alone. Editing lands with a Compile button, not before
    // -- a user who can type into this box but has no way to apply what they typed
    // has been given something worse than a label
    // (juce_CodeEditorComponent.h:237).
    editor.setReadOnly(true);
    editor.setScrollbarThickness(8);
    editor.setColour(juce::CodeEditorComponent::backgroundColourId, Theme::surface);
    editor.setColour(juce::CodeEditorComponent::defaultTextColourId, Theme::textPrimary);
    editor.setColour(juce::CodeEditorComponent::lineNumberBackgroundId, Theme::surfaceSunken);
    editor.setColour(juce::CodeEditorComponent::lineNumberTextId, Theme::textSecondary);

    // No resolveThemeFont() call here -- this panel isn't attached under
    // PluginForgeEditor yet (constructed from its member-initialiser list),
    // so getLookAndFeel() would walk off the top of the tree and resolve
    // against the process-default LookAndFeel: guaranteed wrong, and (worse)
    // that default's fallback substitution for an unrecognised name has been
    // observed to hand back a Typeface with an empty name in this
    // environment, which trips juce_Font.cpp:229's jassert on construction.
    // header/editor keep whatever plain default Label/CodeEditorComponent
    // font already gives them until parentHierarchyChanged() below runs the
    // real resolution, once this panel is actually attached.

    // Seed from whatever is already live, so a panel revealed AFTER a compile
    // shows the live patch instead of staying blank until the next one.
    showSource(processor.currentSource());
}

CodeEditorPanel::~CodeEditorPanel() = default;

void CodeEditorPanel::applyFonts()
{
    header.setFont(resolveThemeFont(header, Theme::Type::body()));
    editor.setFont(resolveThemeFont(editor, Theme::Type::mono()));
    errorBox.applyFontToAllText(resolveThemeFont(errorBox, Theme::Type::mono()));
}

void CodeEditorPanel::parentHierarchyChanged()
{
    applyFonts();
}

void CodeEditorPanel::showSource(const juce::String& faustSource)
{
    // loadContent resets the document and clears its undo history
    // (juce_CodeEditorComponent.h:65-69). That is the intent: this is a view of
    // the current patch, not an accumulating buffer.
    // New source makes any earlier highlight stale -- clear it rather than
    // leaving a selection that no longer points at the line it was drawn for.
    lastHighlightedLine = 0;
    failedSource = false;
    editor.removeColour(juce::CodeEditorComponent::highlightColourId);   // red is for the failing line
    updateHeading();

    if (faustSource.isEmpty())
    {
        editor.loadContent("// No patch compiled yet.\n"
                           "// Describe a plugin below and press Generate.\n");
        return;
    }
    editor.loadContent(faustSource);
}

void CodeEditorPanel::showFailedSource(const juce::String& faustSource, int faustLineNumber)
{
    showSource(faustSource);
    failedSource = true;
    editor.setVisible(true);
    highlightErrorLine(faustLineNumber);
    updateHeading();
}

void CodeEditorPanel::setError(const juce::String& text)
{
    errorBox.setText(text.trimEnd(), juce::dontSendNotification);
    errorBox.moveCaretToTop(false);   // the first line, not the tail
    errorBox.setVisible(text.isNotEmpty());
    updateHeading();
    resized();
}

void CodeEditorPanel::setCodeShown(bool shouldBeShown)
{
    editor.setVisible(shouldBeShown);
    resized();
}

void CodeEditorPanel::updateHeading()
{
    juce::String text = "Faust code, read-only";
    if (errorBox.isVisible())
    {
        text = ! failedSource ? "The request failed."
             : lastHighlightedLine > 0 ? "Line " + juce::String(lastHighlightedLine) + " didn't compile."
                                       : juce::String("The new patch didn't compile.");
        // A failed patch never replaces the one that is loaded.
        if (processor.currentSource().isNotEmpty())
            text << " The previous patch is still loaded.";
    }
    header.setText(text, juce::dontSendNotification);
}

void CodeEditorPanel::placeIn(juce::Rectangle<int> above)
{
    // Keep the bad line in sight as the sheet changes size, unless the user scrolled
    // away from it.
    const int line = lastHighlightedLine - 1, first = editor.getFirstLineOnScreen();
    const bool follow = ! errorLineSeen || (line >= first && line < first + editor.getNumLinesOnScreen());

    setBounds(above);   // the error text has to wrap before it can be measured
    setBounds(above.withTop(above.getBottom() - preferredHeight(above.getHeight())));
    if (follow)
        scrollToErrorLine();
    errorLineSeen = true;
}

void CodeEditorPanel::scrollToErrorLine()
{
    if (lastHighlightedLine > 0)
        editor.scrollToLine(juce::jmax(0, lastHighlightedLine - 1 - editor.getNumLinesOnScreen() / 2));
}

int CodeEditorPanel::preferredHeight(int available) const
{
    const int chrome = kPad * 2 + kHeaderH + kPad;
    const int error  = errorBox.isVisible() ? errorHeight() : 0;
    const int code   = editor.isVisible() ? kCodeH : 0;
    const int gap    = error > 0 && code > 0 ? kPad : 0;
    // Leave some of the knobs in sight, unless the window is too short to read anything.
    const int most = juce::jmax(juce::jmin(available, kMinH), available * 3 / 4);
    return juce::jmin(most, chrome + error + gap + code);
}

int CodeEditorPanel::errorHeight() const
{
    // One line for a compiler message, more for a long one, then it scrolls.
    return juce::jlimit(kMinErrorH, kMaxErrorH, errorBox.getTextHeight() + 12);
}

void CodeEditorPanel::highlightErrorLine(int faustLineNumber)
{
    if (faustLineNumber <= 0)
        return;   // this particular error carried no line info -- nothing to point at

    const int numLines = document.getNumLines();
    if (numLines <= 0)
        return;

    // CodeDocument lines are 0-based (juce_CodeDocument.h:129-130: "Lines are
    // numbered from zero"); Faust's are 1-based. Clamp into range rather than
    // reject an out-of-range line outright -- a stale line number from an
    // error against a slightly different source is still closer to useful
    // pointing at the nearest real line than pointing at nothing.
    const int zeroIndexed = juce::jlimit(0, numLines - 1, faustLineNumber - 1);
    const juce::CodeDocument::Position start(document, zeroIndexed, 0);
    const juce::CodeDocument::Position end(document, zeroIndexed,
                                            document.getLine(zeroIndexed).length());
    editor.setColour(juce::CodeEditorComponent::highlightColourId, Theme::danger.withAlpha(0.4f));
    editor.selectRegion(start, end);
    lastHighlightedLine = faustLineNumber;
    errorLineSeen = false;
    scrollToErrorLine();
}

void CodeEditorPanel::copySource()
{
    // Both, because the usual next step is pasting them into another model.
    juce::StringArray parts;
    if (errorBox.isVisible()) parts.add(errorBox.getText());
    if (editor.isVisible())   parts.add(document.getAllContent());
    juce::SystemClipboard::copyTextToClipboard(parts.joinIntoString("\n\n"));

    // Transient confirmation, not a status line this panel doesn't have.
    // One-shot via a member Timer -- see the class header comment for why
    // this isn't juce::Timer::callAfterDelay.
    copyButton.setButtonText("Copied!");
    startTimer(900);
}

void CodeEditorPanel::timerCallback()
{
    stopTimer();
    copyButton.setButtonText("Copy");
}

void CodeEditorPanel::resized()
{
    auto area = getLocalBounds().reduced(kPad * 2, kPad);
    auto headerRow = area.removeFromTop(kHeaderH);
    closeButton.setBounds(headerRow.removeFromRight(56));
    headerRow.removeFromRight(6);
    copyButton.setBounds(headerRow.removeFromRight(68));
    headerRow.removeFromRight(6);
    header.setBounds(headerRow);
    area.removeFromTop(kPad);

    if (errorBox.isVisible())
    {
        errorBox.setSize(area.getWidth(), errorBox.getHeight());   // wrap it, then measure it
        // Alone it takes everything. With code it gives way first when space is short.
        errorBox.setBounds(area.removeFromTop(
            editor.isVisible() ? juce::jmin(errorHeight(), area.getHeight() / 2) : area.getHeight()));
        area.removeFromTop(kPad);
    }
    editor.setBounds(area);
}

void CodeEditorPanel::paint(juce::Graphics& g)
{
    g.fillAll(Theme::surface);
    g.setColour(errorBox.isVisible() ? Theme::danger : Theme::outline);
    g.fillRect(getLocalBounds().removeFromTop(errorBox.isVisible() ? 2 : 1));
}
