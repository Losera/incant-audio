#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include "ForgeLookAndFeel.h"
#include "ProblemReport.h"
#include "Theme.h"

// "Report a problem": the user says what went wrong, sees exactly what the file will
// hold, and saves it on their own computer. Covers the knobs while it is open.
class ReportPanel : public juce::Component
{
public:
    explicit ReportPanel(PluginForgeProcessor& p) : processor(p)
    {
        addAndMakeVisible(note);
        note.setBorderSize({});
        note.setMinimumHorizontalScale(0.8f);

        addAndMakeVisible(saveButton);
        saveButton.onClick = [this] { save(); };
        addAndMakeVisible(showButton);
        showButton.setTooltip("Open the folder with your reports");
        showButton.onClick = [this] { saved.revealToUser(); };
        addAndMakeVisible(closeButton);
        closeButton.onClick = [this] { if (onClose) onClose(); };

        addAndMakeVisible(words);
        words.setTitle("What went wrong");
        words.setMultiLine(true, true);
        words.setReturnKeyStartsNewLine(true);
        words.onTextChange = [this] { changed(); };

        addAndMakeVisible(preview);
        preview.setTitle("What the file will hold");
        preview.setMultiLine(true, false);
        preview.setReadOnly(true);
        preview.setCaretVisible(false);
        preview.setColour(juce::TextEditor::backgroundColourId, Theme::surfaceSunken);
        preview.setColour(juce::TextEditor::textColourId,       Theme::textSecondary);
    }

    std::function<void()> onClose;

    // Reads the plugin as it is now. What the user typed before stays.
    void open(const juce::String& errorShown)
    {
        report = ProblemReport::collect(processor, words.getText(), errorShown);
        changed();
        preview.moveCaretToTop(false);
        words.grabKeyboardFocus();
    }

    void parentHierarchyChanged() override
    {
        note.setFont(resolveThemeFont(note, Theme::Type::body()));
        words.applyFontToAllText(resolveThemeFont(words, Theme::Type::body()));
        words.setTextToShowWhenEmpty("What went wrong, and what did you expect?", Theme::textSecondary);
        preview.applyFontToAllText(resolveThemeFont(preview, Theme::Type::mono()));
    }

    void paint(juce::Graphics& g) override { g.fillAll(Theme::surface); }

    void resized() override
    {
        auto area = getLocalBounds().reduced(12, 8);
        auto top = area.removeFromTop(24);
        closeButton.setBounds(top.removeFromRight(60));
        top.removeFromRight(6);
        (saved == juce::File() ? saveButton : showButton).setBounds(top.removeFromRight(90));
        top.removeFromRight(12);
        note.setBounds(top);
        area.removeFromTop(8);
        words.setBounds(area.removeFromTop(juce::jmin(64, area.getHeight() / 2)));
        area.removeFromTop(8);
        preview.setBounds(area);
    }

    juce::String textForTest() const    { return preview.getText(); }
    juce::String noteForTest() const    { return note.getText(); }
    juce::File   savedForTest() const   { return saved; }
    void typeForTest(const juce::String& t) { words.setText(t, juce::sendNotificationSync); }
    void clickSaveForTest()             { saveButton.triggerClick(); }
    juce::File folder = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
                            .getChildFile("Incant Audio").getChildFile("Problem reports");

private:
    juce::String text() const { return juce::JSON::toString(report); }

    void changed()
    {
        saved = juce::File();
        if (auto* object = report.getDynamicObject())
            object->setProperty("what_happened", ProblemReport::toLines(words.getText()));
        preview.setText(text(), juce::dontSendNotification);
        say("This is all the file will hold. It stays on your computer, and nothing is sent.");
    }

    void save()
    {
        const auto file = folder.getChildFile("problem " + juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M")
                                              + ".json").getNonexistentSibling();
        if (folder.createDirectory().failed() || ! file.replaceWithText(text(), false, false, "\n"))
        {
            say("The report could not be saved in " + folder.getFullPathName() + ".");
            return;
        }
        saved = file;
        say("Saved: " + file.getFullPathName());
    }

    void say(const juce::String& message)
    {
        note.setText(message, juce::dontSendNotification);
        note.setTooltip(message);
        saveButton.setVisible(saved == juce::File());
        showButton.setVisible(saved != juce::File());
        resized();
    }

    PluginForgeProcessor& processor;
    juce::var  report;
    juce::File saved;
    juce::Label note;
    juce::TextButton saveButton { "Save report" }, showButton { "Show file" }, closeButton { "Close" };
    juce::TextEditor words, preview;
};
