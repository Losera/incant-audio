#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include "LoudnessMatch.h"
#include "PluginProcessor.h"
#include "Theme.h"

// Two versions of the same patch, A and B, written by two models. One plays, and the
// user switches between them and keeps one (ADR-049). The strip holds what is needed to
// bring each back. The editor does the switching.
class CompareStrip : public juce::Component
{
public:
    struct Version
    {
        juce::String code, provider, model;
        juce::String check;                       // "safe", "unsafe" or "unchecked"
        juce::StringArray why;
        PluginForgeProcessor::SlotValues values;  // the knobs, as the user left them
        UiIr::Layout face;
        bool faceAsked = false;
        bool broken    = false;                   // did not compile here
        Loudness loudness;
    };

    CompareStrip()
    {
        for (size_t i = 0; i < 2; ++i)
        {
            addAndMakeVisible(pick[i]);
            pick[i].setToggleable(true);
            pick[i].setConnectedEdges(i == 0 ? juce::Button::ConnectedOnRight : juce::Button::ConnectedOnLeft);
            pick[i].setColour(juce::TextButton::buttonOnColourId, Theme::textPrimary);
            pick[i].setColour(juce::TextButton::textColourOnId,   Theme::background);
            pick[i].onClick = [this, i] { if (onPick) onPick(static_cast<int>(i)); };
        }
        addAndMakeVisible(note);
        note.setMinimumHorizontalScale(0.8f);
        addAndMakeVisible(keep);
        keep.setTooltip("Stop comparing and stay with this one. The other version is discarded, "
                        "and this one plays at its own loudness again.");
        keep.onClick = [this] { if (onKeep && ! isSwitching()) onKeep(); };
    }

    std::function<void(int)> onPick;
    std::function<void()>    onKeep;

    void begin(Version a, Version b)
    {
        versions = { std::move(a), std::move(b) };
        playing = 0;
        pending = -1;
        refresh();
    }

    // One switch at a time: the buttons do nothing while one is pending. They aren't
    // disabled, because a disabled button loses the keyboard focus.
    void setPending(int i)      { pending = i; refresh(); }
    void setPlaying(int i)      { playing = i; pending = -1; refresh(); }
    void markBroken(int i)
    {
        if (pickButton(i).hasKeyboardFocus(false))
            pickButton(playing).grabKeyboardFocus();
        version(i).broken = true;
        pending = -1;
        refresh();
    }
    bool isSwitching() const    { return pending >= 0; }
    int  playingIndex() const   { return playing; }
    int  pendingIndex() const   { return pending; }
    Version& version(int i)     { return versions[static_cast<size_t>(i)]; }
    Version& current()          { return version(playing); }
    Version& other()            { return version(1 - playing); }

    juce::Button& pickButton(int i) { return pick[static_cast<size_t>(i)]; }
    juce::Button& keepButton()      { return keep; }
    juce::String  noteText() const  { return note.getText(); }

    void resized() override
    {
        auto area = getLocalBounds().reduced(0, 3);
        keep.setBounds(area.removeFromRight(72));
        area.removeFromRight(Theme::Space::md);
        const int w = juce::jmin(240, (area.getWidth() - kNoteW) / 2);
        pick[0].setBounds(area.removeFromLeft(w));
        pick[1].setBounds(area.removeFromLeft(w));
        area.removeFromLeft(Theme::Space::md);
        note.setBounds(area);
    }

private:
    static constexpr int kNoteW = 230;

    static juce::String letter(int i) { return i == 0 ? "A" : "B"; }

    // "meta-llama/llama-3.3-70b-instruct:free" is too long for a button. The tooltip
    // has all of it.
    static juce::String shortName(const Version& v)
    {
        const auto name = v.model.isNotEmpty() ? v.model : v.provider;
        return name.fromLastOccurrenceOf("/", false, false).upToFirstOccurrenceOf(":free", false, false);
    }

    static juce::String said(const Version& v)
    {
        return v.check == "safe" ? "passed" : v.check == "unsafe" ? "failed" : "not checked";
    }

    void refresh()
    {
        for (int i = 0; i < 2; ++i)
        {
            const auto& v = version(i);
            auto& b = pickButton(i);
            b.setButtonText(letter(i) + "  " + shortName(v));
            b.setToggleState(i == playing, juce::dontSendNotification);
            b.setEnabled(! v.broken);
            b.setTooltip("Version " + letter(i) + ", written by " + v.model + " (" + v.provider + ")"
                         + (v.why.isEmpty() ? juce::String() : "\nSound check: " + v.why.joinIntoString("; ")));
        }
        keep.setButtonText("Keep " + letter(playing));

        const auto a = said(version(0)), b = said(version(1));
        const int broken = version(0).broken ? 0 : version(1).broken ? 1 : -1;
        note.setText(broken >= 0        ? letter(broken) + " didn't compile here."
                     : a != b           ? "Sound check: A " + a + ", B " + b + "."
                     : a == "not checked" ? juce::String("Sound not checked. Pick by ear.")
                                        : "Sound check: both " + a + ".",
                     juce::dontSendNotification);
        note.setColour(juce::Label::textColourId,
                       broken >= 0 || a == "failed" ? Theme::progress : Theme::textSecondary);
        note.setTooltip("The check catches broken sound, not dull sound. Once each version has played "
                        "for a moment, the louder one is turned down to match.");
    }

    std::array<Version, 2> versions;
    int playing = 0;
    int pending = -1;       // being compiled, or -1

    std::array<juce::TextButton, 2> pick;
    juce::Label note;
    juce::TextButton keep { "Keep A" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompareStrip)
};
