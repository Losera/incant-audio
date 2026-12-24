#pragma once
#include "ForgeLookAndFeel.h"
#include "ThemeValidate.h"
#include "UiIr.h"
#include <cmath>

// ── GeneratedFaceLookAndFeel ─────────────────────────────────────────────────
// ADR-035 Step 3 (docs/design/incant-ui/GENERATION_PLAN.md "Gaps 2 + 3",
// docs/sessions/018-incant-ui-faces-and-shell.md §A3). A LookAndFeel built from
// a generated patch's UiIr::Theme, attached to `paramGridPanel` ONLY so that
// panel reads as its own product while the shell around it (title band, prompt
// column, keyboard, sample browser) stays Ember Console.
//
// ── Why it subclasses ForgeLookAndFeel ──────────────────────────────────────
// ForgeLookAndFeel already proved (by reading every candidate virtual's real
// JUCE 7.0.9 body — see its header) that LookAndFeel_V4's draw* methods are
// flat and entirely findColour()-driven, so a themed `ColourScheme` is the
// whole job for colour. ForgeLookAndFeel draws the knobs and sliders for both.
// Subclassing inherits that ColourScheme-first result plus the three real
// overrides ForgeLookAndFeel carries (getTextButtonFont, createSliderTextBox,
// getTypefaceForFont) and its five embedded typefaces, and this class re-runs
// exactly one thing in its constructor: setColourScheme(), with the nine slots
// filled from the theme instead of the Theme:: constants.
//
// COST: the base constructor reloads the five typefaces, so an active face
// holds a second copy of them (~1-2 MB) for as long as it is attached. Accepted
// for A3a. A3c ADDS five more typefaces of its own (the theme.display/readout
// embedded face set below) rather than factoring the shared ones out --
// the "so this stops duplicating" refactor this comment used to promise A3c
// would do is now itself DEFERRED, not delivered: sharing typeface ownership
// with ForgeLookAndFeel would mean changing how the base class's five fonts
// are constructed (its own header ties them to `ForgeLookAndFeel`'s member
// initialiser list), which is a materially bigger change than "add five
// fonts and a dispatch table" and belongs in its own piece of work. So: ten
// embedded typefaces total now duplicate for as long as a face is attached
// (~2-4 MB), a larger but still bounded and still-accepted cost -- font
// FILES, not per-frame allocation, and nothing on the audio thread.
//
// ── Lifetime (identical contract to ForgeLookAndFeel, one level down) ────────
// juce::Component holds a `WeakReference<LookAndFeel> lookAndFeel`
// (juce_Component.h:2571); ~Component releases it when that member destructs
// (juce_Component.cpp:177 — no explicit LnF handling), and ~LookAndFeel asserts
// the weak-ref count is zero (juce_LookAndFeel.cpp:71). So whatever owns a
// GeneratedFaceLookAndFeel must outlive `paramGridPanel`, AND the panel must be
// detached (`setLookAndFeel(nullptr)`) before this object is replaced during a
// live recompile. Both are handled in PluginEditor: `faceLnf` is a
// std::unique_ptr member declared right after `lnf` and therefore before
// `paramGridPanel` (PluginEditor.h), PluginForgeEditor::applyGeneratedFace()
// detaches before it resets the pointer, and ~PluginForgeEditor detaches the
// panel before anything is torn down.
//
// No juce::Font or Typeface::Ptr is stored HERE beyond what the base already
// owns as members — nothing at namespace or static scope — so the
// static-deinit-order trap Theme.h documents does not apply.
class GeneratedFaceLookAndFeel : public ForgeLookAndFeel
{
public:
    // `raw` is a UiIr::Theme straight off the IR — possibly hand-authored,
    // LLM-produced or restored from a stale state blob. It is run through
    // ThemeValidate::validate() here, so every colour used below is guaranteed
    // parseable and to clear the WCAG thresholds (a failing field is already
    // the Ember token by the time this reads it).
    explicit GeneratedFaceLookAndFeel(const UiIr::Theme& raw)
        : spaceGroteskBold        (juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::SpaceGroteskBold_ttf,
                                                                            (size_t) PluginForgeFonts::SpaceGroteskBold_ttfSize)),
          barlowCondensedSemiBold (juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::BarlowCondensedSemiBold_ttf,
                                                                            (size_t) PluginForgeFonts::BarlowCondensedSemiBold_ttfSize)),
          oswaldSemiBold          (juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::OswaldSemiBold_ttf,
                                                                            (size_t) PluginForgeFonts::OswaldSemiBold_ttfSize)),
          archivoBold             (juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::ArchivoBold_ttf,
                                                                            (size_t) PluginForgeFonts::ArchivoBold_ttfSize)),
          ibmPlexMonoRegular      (juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::IBMPlexMonoRegular_ttf,
                                                                            (size_t) PluginForgeFonts::IBMPlexMonoRegular_ttfSize))
    {
        const UiIr::Theme t = ThemeValidate::validate(raw).theme;
        // A3c: this class's OWN copy of the two typography enums, used by
        // createSliderTextBox() below and by displayFont()/readoutFont().
        // Deliberately NOT taken as a parameter at call time from
        // ParamGridPanel's `activeTheme` -- that field is a SEPARATE copy of
        // the same fact, set independently by applyUiIr(), and the two can
        // desync: a test (EditorSessionTest scenario 50) that calls
        // applyGeneratedFace() directly, the way the production compile-
        // success callback calls it (PluginEditor.cpp) rather than only
        // through the full applyUiIr()-then-applyGeneratedFace() sequence,
        // reproduced exactly that desync live -- activeTheme.display stayed
        // "engraved" from the PREVIOUS layout while this constructor built a
        // face from "grotesk", and every label kept rendering Pirata One.
        // Storing the enum HERE, on the object that is actually the single
        // source of truth for "what face is attached," makes that class of
        // bug structurally impossible: there is no second copy left to
        // disagree with it.
        themeDisplayEnum = t.display;
        themeReadoutEnum = t.readout;

        const juce::Colour surface = toColour(t.surface, Theme::surface);
        const juce::Colour text    = toColour(t.text,    Theme::textPrimary);
        const juce::Colour line    = readable(toColour(t.line, Theme::outline), surface, text);
        const juce::Colour accent  = toColour(t.accent,  Theme::accent);

        // Same nine-slot order and same role assignments ForgeLookAndFeel
        // documents (UIColour: windowBackground, widgetBackground,
        // menuBackground, outline, defaultText, defaultFill, highlightedText,
        // highlightedFill, menuText — juce_LookAndFeel_V4.h:46-56; position,
        // not name, decides which is which).
        //
        // The accent marks a value, as in ForgeLookAndFeel, so the slider colours are
        // set by name below and the scrollbar gets the outline colour.
        //
        // highlightedText sits ON TOP of highlightedFill (the accent) — button
        // text-on, popup highlight. ForgeLookAndFeel hard-codes Theme::background
        // there because its surface is always near-black; a generated face can
        // be light (Iron Strip), so pick whichever of surface / text reads
        // better against the accent rather than assuming a dark ground.
        // Black or white when neither does: one of those always reaches 4.5:1.
        const juce::Colour fill = surface.overlaidWith(accent);
        const auto onFill = [fill](juce::Colour c) { return contrast(fill.overlaidWith(c), fill); };
        const auto better = [&onFill](juce::Colour a, juce::Colour b) { return onFill(a) >= onFill(b) ? a : b; };
        juce::Colour onAccent = better(surface, text);
        if (onFill(onAccent) < 4.5)
            onAccent = better(juce::Colours::black, juce::Colours::white);

        setColourScheme ({
            surface,   // windowBackground
            surface,   // widgetBackground
            surface,   // menuBackground
            line,      // outline
            text,      // defaultText
            line,      // defaultFill      -- scrollbar, caret, selected text
            onAccent,  // highlightedText
            accent,    // highlightedFill  -- a pressed button
            text       // menuText
        });
        setColour(juce::Slider::thumbColourId,            accent);
        setColour(juce::Slider::trackColourId,            accent);
        setColour(juce::Slider::rotarySliderFillColourId, accent);
        setColour(juce::TextEditor::highlightedTextColourId, text);
        titleColour = toColour(t.textDim, Theme::textSecondary);

        // The part of a control's range it hasn't reached. The design's 10% ink
        // could not be seen, so it is as strong as the outline.
        trackColour = line;

        // ADR-038 F2: chip-styled ToggleButton colours, stored for the same
        // reason trackColour is -- drawToggleButton() below needs them on
        // every paint and neither is a ColourScheme UIColour slot. `onAccent`
        // (just computed above for the highlightedText slot) is reused
        // verbatim rather than hard-coding `surface`: the mockup's own words
        // are "surface text colour when on", but this class already resolved
        // the WCAG-aware choice between surface and text for "text sitting on
        // the accent fill", and a light-theme face (Iron Strip) can have an
        // accent surface itself doesn't read against -- reusing onAccent
        // keeps chip-on-text and every other accent-backed label in this face
        // consistent instead of introducing a second, possibly-disagreeing
        // rule for the same visual situation.
        chipOnFill  = accent;
        chipOnText  = onAccent;
        chipOffLine = line;
        chipOffText = toColour(t.textDim, Theme::textSecondary);
    }

    // The SAME validated accent this constructor just built its ColourScheme
    // from, exposed statically so a caller that does not (yet) have a
    // GeneratedFaceLookAndFeel instance can still know what accent one WOULD
    // resolve to. Exists for ParamGridPanel::setFaceAccent(), called from
    // PluginEditor::applyGeneratedFace() to re-colour already-built slider
    // widgets to match -- see that function's own comment for why a second,
    // separate colour source is needed at all. `theme == UiIr::Theme{}`
    // (the detach sentinel) is a caller concern, not this function's; it
    // still returns a real (Ember) colour for that input, same as the
    // constructor would.
    static juce::Colour resolvedAccent(const UiIr::Theme& raw)
    {
        return toColour(ThemeValidate::validate(raw).theme.accent, Theme::accent);
    }

    // ── A3c: theme.display / theme.readout typography ───────────────────────
    // The five embedded families new to A3c, dispatched by the exact literal
    // name their own name-table carries (verified per-file with fontTools --
    // each was renamed after instancing/download so the family FIELD bakes in
    // the weight and the subfamily reads "Regular", the same convention
    // BigShouldersDisplaySemiBold/WorkSansSemiBold already use above, which is
    // what makes dispatch-by-getTypefaceName() unambiguous). Falls through to
    // ForgeLookAndFeel::getTypefaceForFont for the five Ember faces (a face
    // whose theme.display resolves to "engraved" asks for "Pirata One" by
    // name, same as the shell) and, beneath that, LookAndFeel_V4's platform
    // default.
    juce::Typeface::Ptr getTypefaceForFont(const juce::Font& font) override
    {
        const auto& name = font.getTypefaceName();

        if (name == "Space Grotesk Bold")         return spaceGroteskBold;
        if (name == "Barlow Condensed SemiBold")  return barlowCondensedSemiBold;
        if (name == "Oswald SemiBold")             return oswaldSemiBold;
        if (name == "Archivo Bold")                return archivoBold;
        if (name == "IBM Plex Mono")               return ibmPlexMonoRegular;

        return ForgeLookAndFeel::getTypefaceForFont(font);
    }

    // theme.readout drives the SLIDER'S OWN value textbox -- ForgeLookAndFeel's
    // own override of this (inherited otherwise) hardcodes Theme::Type::
    // caption(), which names "Work Sans" at 11px; every generated face wants
    // its readout in `readoutFamilyFor(theme.readout)` instead (IBM Plex Mono
    // for every worked mockup; Barlow Condensed SemiBold only for a `pedal`
    // archetype that chose the condensed-sans readout option per
    // llm/prompts/ui_face_prompt.md:85). Base implementation unchanged
    // (LookAndFeel_V2::createSliderTextBox, juce_LookAndFeel_V2.cpp:1607-1629)
    // -- only the font differs from ForgeLookAndFeel's own override.
    juce::Label* createSliderTextBox(juce::Slider& slider) override
    {
        auto* l = juce::LookAndFeel_V2::createSliderTextBox(slider);
        l->setFont(readoutFont(Theme::Type::caption().getHeight()));
        return l;
    }

    // Called by ParamGridPanel (control name labels, applyPresentation) and
    // ContentArea (section headings, paint()) once they already know a
    // GeneratedFaceLookAndFeel is attached (via dynamic_cast on their own
    // getLookAndFeel()). Deliberately take no enum argument -- see
    // themeDisplayEnum's own declaration for why the caller must not supply
    // a second copy of a fact this object already owns. `height` is whatever
    // Theme::Type::label()/sectionTitle() already fixed for that role -- only
    // the FAMILY changes, the size scale this codebase already tuned per
    // role does not.
    juce::Colour titleColour;   // section titles (UiIr.h: textDim)

    juce::Font displayFont(float height)
    {
        return namedFont(displayFamilyFor(themeDisplayEnum), height);
    }

    juce::Font readoutFont(float height)
    {
        return namedFont(readoutFamilyFor(themeReadoutEnum), height);
    }

    // The enum-to-family mapping is public (not just used internally) so a
    // test can assert it directly without constructing a Font/Graphics
    // context. "slab" is a deliberately imperfect label: Oswald is a
    // condensed grotesque, not a true slab serif, but it is the fourth worked
    // mockup face (Echo Plate) and the only remaining UiIr enum bucket once
    // grotesk/condensed-sans/geometric-sans take the other three faces' own
    // literal family names -- recorded here so a future reader is not misled
    // into expecting an actual slab serif is embedded.
    static juce::String displayFamilyFor(const std::string& display)
    {
        if (display == "grotesk")         return "Space Grotesk Bold";
        if (display == "condensed-sans")  return "Barlow Condensed SemiBold";
        if (display == "geometric-sans")  return "Archivo Bold";
        if (display == "slab")            return "Oswald SemiBold";
        return "Pirata One";   // "engraved", and any value this build predates
    }

    static juce::String readoutFamilyFor(const std::string& readout)
    {
        if (readout == "condensed-sans")  return "Barlow Condensed SemiBold";
        return "IBM Plex Mono";   // "mono", and any value this build predates
    }

    // ADR-038 F2 (docs/sessions/020-generated-faces-v2.md, Track F): chip-
    // styled toggle. Replaces LookAndFeel_V4's default -- a small rounded
    // tick box plus a left-aligned label (juce_LookAndFeel_V4.cpp:328-350,
    // `drawToggleButton` calling `drawTickBox` at a fixed 4px inset) -- with
    // a full-bounds filled-or-outlined chip, matching the mockup's SAW/SQR/TRI
    // and FREEZE/REVERSE rows. `ForgeLookAndFeel`'s own audit (this file's
    // parent, see its header comment) said ColourScheme alone covered
    // drawToggleButton; that was true for a plain checkbox-style toggle and
    // is no longer true for a chip, which needs to be selectable-pill shaped,
    // not tick-plus-label -- so this is the first bespoke override for it in
    // either class.
    //
    // Applies to EVERY ToggleButton this LookAndFeel draws, not only ChipRow
    // members: a lone Button/CheckButton-kind param (ParamGridPanel.cpp's
    // ToggleButton branch, unchanged by F2) gets the same chip look, which is
    // exactly right for a mockup pair like FREEZE/REVERSE -- two independent
    // boolean params drawn side by side, not one ChipRow.
    void drawToggleButton(juce::Graphics& g, juce::ToggleButton& button,
                          bool /*shouldDrawButtonAsHighlighted*/, bool /*shouldDrawButtonAsDown*/) override
    {
        const auto bounds = button.getLocalBounds().toFloat().reduced(1.0f);
        constexpr float corner = 3.0f;

        if (button.getToggleState())
        {
            g.setColour(chipOnFill);
            g.fillRoundedRectangle(bounds, corner);
            g.setColour(chipOnText);
        }
        else
        {
            g.setColour(chipOffLine);
            g.drawRoundedRectangle(bounds, corner, 1.0f);
            g.setColour(chipOffText);
        }

        // GKnob.dc.html's chip spec: mono readout family, 9-10px, ~.1em
        // tracking. readoutFont() is this class's own public method (above),
        // theme-aware the same way every other label in this face is.
        g.setFont(readoutFont(9.5f).withExtraKerningFactor(0.1f));
        g.drawFittedText(button.getButtonText(), bounds.getSmallestIntegerContainer(),
                         juce::Justification::centred, 1);
    }

private:
    // ADR-038 F2: see drawToggleButton() above. Same "computed once in the
    // constructor, not a ColourScheme slot" shape as trackColour.
    juce::Colour chipOnFill  = Theme::accent;
    juce::Colour chipOnText  = Theme::background;
    juce::Colour chipOffLine = Theme::outline;
    juce::Colour chipOffText = Theme::textPrimary;

    // A3c: the five typefaces new to this class, loaded once per attach --
    // see the COST note at the top of this file's header comment. Same
    // lifetime shape ForgeLookAndFeel's own five already establish: members
    // of an object that is a by-value/unique_ptr member up the ownership
    // chain (PluginEditor's `faceLnf`), destroyed well before static deinit.
    juce::Typeface::Ptr spaceGroteskBold, barlowCondensedSemiBold, oswaldSemiBold,
                        archivoBold, ibmPlexMonoRegular;

    // A3c: this face's validated theme.readout, for createSliderTextBox()
    // above. Set once in the constructor; never mutated afterward (a face is
    // replaced wholesale on the next compile, never edited in place).
    std::string themeDisplayEnum = "engraved";
    std::string themeReadoutEnum = "mono";

    // Builds a Font from a literal family NAME. ForgeLookAndFeel's own private
    // resolveFont() takes the opposite input (an existing Theme::Type::*()
    // Font, re-resolving only its typeface) and is not reachable from here
    // (private to that class) -- this is the shape displayFont()/
    // readoutFont() need instead, since their caller supplies an ENUM string,
    // not a pre-built Font.
    juce::Font namedFont(const juce::String& family, float height)
    {
        return juce::Font(getTypefaceForFont(juce::Font(family, height, juce::Font::plain)))
                   .withHeight(height);
    }

    // `line` outlines this face's controls, and designs often pick one too faint to
    // see. Move it towards the text colour until it reaches 3:1 on the surface.
    static juce::Colour readable(juce::Colour line, juce::Colour surface, juce::Colour text)
    {
        const auto start = surface.overlaidWith(line), end = surface.overlaidWith(text);
        auto c = start;
        for (float t = 0.0f; t < 1.0f && contrast(c, surface) < 3.0; t += 0.05f)
            c = start.interpolatedWith(end, t);
        return c;
    }

    static double contrast(juce::Colour a, juce::Colour b)
    {
        const auto rgb = [](juce::Colour c) {
            return ThemeValidate::parseColour("#" + c.toDisplayString(false).toStdString());
        };
        return ThemeValidate::contrastRatio(rgb(a), rgb(b));
    }

    // ThemeValidate returns colour strings and no juce type by design (its test
    // links nothing a UiIr round-trip does not). This is the one place a
    // validated string becomes a juce::Colour.
    static juce::Colour toColour(const std::string& s, juce::Colour fallback)
    {
        const auto c = ThemeValidate::parseColour(s);
        if (! c.valid)          // unreachable after validate(); defensive only
            return fallback;
        return juce::Colour::fromFloatRGBA(static_cast<float>(c.r),
                                           static_cast<float>(c.g),
                                           static_cast<float>(c.b),
                                           static_cast<float>(c.a));
    }
};
