#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include "Theme.h"
#include "BinaryData.h"
#include "GKnobGeometry.h"
#include <cmath>

// ── ForgeLookAndFeel ─────────────────────────────────────────────────────────
// LookAndFeel_V4 subclass giving generated plugins a styled, non-default look
// (session 002, Part B, item B2: docs/sessions/002-refine-loop-and-ui-redesign.md
// lines 355-380). Header-only, matching Theme.h/ParamGridLayout.h's convention in
// this directory -- PluginEditor.cpp already sits in seven target_sources lists
// in host/CMakeLists.txt, so a .cpp companion here means seven edit sites and
// link-error risk for no behavioural gain.
//
// APPROACH TAKEN: colour-scheme-first, per docs/sessions/002-handoff-README.md's
// stated (and until this file, unverified) hypothesis that
// LookAndFeel_V4::drawRotarySlider et al. are already flat, findColour()-driven
// implementations, so a Theme-built ColourScheme may solve most of "looks
// unstyled" before any bespoke drawXxx is written. Verified by reading every
// candidate virtual's real JUCE 7.0.9 implementation (not recalled), not by
// assuming the hypothesis holds:
//   - drawRotarySlider / drawLinearSlider / getSliderThumbRadius
//     (juce_LookAndFeel_V4.cpp:1064-1112, 963-1055, 957-961): flat arcs/tracks,
//     every colour from findColour(), no bevel or gradient. ColourScheme alone
//     covers these.
//   - drawButtonBackground / drawToggleButton / drawTickBox
//     (juce_LookAndFeel_V4.cpp:281-372): flat rounded-rect fill + rounded tick
//     box, colour-driven throughout. ColourScheme alone covers these too.
//   - fillTextEditorBackground / drawTextEditorOutline
//     (juce_LookAndFeel_V4.cpp:676-707, delegating to
//     juce_LookAndFeel_V2.cpp:1164-1167 for the non-AlertWindow case): a flat
//     fill and a 1-2px flat-colour rect outline. ColourScheme alone covers
//     these. (This is also the fix for PromptPanel's promptInput TextEditor,
//     which sets no colours of its own -- see PromptPanel.h/.cpp -- and was
//     rendering in stock JUCE white-on-black before this file existed; errorBox
//     already sets its own colours explicitly and is unaffected either way.)
//   - drawScrollbar / getDefaultScrollbarWidth (juce_LookAndFeel_V4.cpp:629-646):
//     already a flat 8px rounded thumb with no track paint (ScrollBar::
//     backgroundColourId defaults to transparent, juce_LookAndFeel_V4.cpp:1360).
//     ColourScheme alone covers this.
//   - createSliderButton (juce_LookAndFeel_V2.cpp:1589-1592): returns a plain
//     TextButton("+"/"-", {}), added as a child of the Slider
//     (juce_Slider.cpp:611-612) with no LookAndFeel of its own -- it inherits
//     PluginForgeEditor's via the normal Component::getLookAndFeel()
//     parent-chain lookup the moment setLookAndFeel(&lnf) is called on the
//     editor. Already covered, and already picks up the getTextButtonFont
//     override below.
//
// Two virtuals ARE overridden below, both purely typographic, because
// ColourScheme has no font opinion and each has a real, cited gap:
//   - getTextButtonFont: LookAndFeel_V4's own default
//     (juce_LookAndFeel_V4.cpp:276-279) is jmin(16, buttonHeight*0.6) in
//     whatever the platform default typeface is -- nowhere on Theme::Type's
//     scale.
//   - createSliderTextBox: LookAndFeel_V2's default (juce_LookAndFeel_V2.cpp:
//     1607-1629) wires every colour through findColour() (already correct via
//     ColourScheme) but never touches the Label's font, and none of
//     ParamGridPanel.cpp's setTextBoxStyle() call sites (:228,246,257,261,265,
//     271) set one either -- it would render in the JUCE default Label font
//     otherwise, the one remaining "obviously a stock JUCE app" tell.
//
// Two virtuals from the session-002 candidate list are DELIBERATELY left
// un-overridden -- not just untried, but a considered decision that overriding
// them would be a regression:
//   - getLabelFont: LookAndFeel_V2's default (juce_LookAndFeel_V2.cpp:
//     1300-1303) returns label.getFont() -- i.e. whatever the label's own
//     setFont() call already chose. Every Label in this app already calls
//     Theme::Type::*() explicitly at construction, B1's own type-scale work
//     (CodeEditorPanel.cpp:10,24, KeyboardPanel.cpp:47, ParamGridPanel.cpp:133).
//     A LookAndFeel override returning one fixed font would stomp that
//     per-label differentiation (heading vs. label vs. caption vs. mono),
//     undoing B1 rather than extending it.
//   - drawLabel: LookAndFeel_V2's default (juce_LookAndFeel_V2.cpp:1305-1331)
//     already reads getLabelFont() (untouched, see above) and
//     findColour(Label::textColourId/backgroundColourId), which per-label
//     setColour() calls already override where B1 wanted something different
//     (CodeEditorPanel.cpp:11, KeyboardPanel.cpp:48, PromptPanel.cpp:143) and
//     which ColourScheme now supplies a sane default for everywhere else
//     (Label::backgroundColourId is forced transparent in initialiseColours(),
//     juce_LookAndFeel_V4.cpp:1355). Nothing left to fix.
//
// Lifetime contract (both directions load-bearing, satisfied in
// PluginEditor.h/.cpp, not here): this object must outlive every Component
// that points at it (declared before the child panels in PluginEditor.h), and
// setLookAndFeel(nullptr) must be called on whatever owns it before this
// object is destroyed -- ~LookAndFeel() asserts if anything still points at it
// (juce_LookAndFeel.cpp).
//
// No juce::Font is ever stored here -- only Theme::Type::*() calls made at
// paint/construction time inside function bodies below -- so the Font-global
// static-deinit-order trap (Theme.h's own header comment; a real leak this
// project already hit once) does not apply: nothing here is static-duration.
//
// ── Bundled typefaces (Ember Console repaint, Phase 2) ─────────────────────
// Theme::Type::*() now names four custom faces (Pirata One, Big Shoulders
// Display SemiBold, Work Sans, JetBrains Mono), embedded via
// host/CMakeLists.txt's PluginForgeAssets target rather than resolved by
// name from the host OS -- verified 2026-08-24 via `fc-list` that none of
// the four are installed on the dev machine, and there is no reason to
// expect a user's machine to have them either. getTypefaceForFont (virtual
// at juce_LookAndFeel.h:176) is JUCE's hook for this: dispatch on
// font.getTypefaceName() and build a Typeface::Ptr from the embedded bytes
// via Typeface::createSystemTypefaceFor(const void*, size_t)
// (juce_Typeface.h:73), falling through to LookAndFeel_V4::getTypefaceForFont
// (itself unoverridden -- resolves to the base LookAndFeel implementation,
// juce_LookAndFeel.cpp:118) for the platform default and anything else.
//
// The five Typeface::Ptr members below are the SAME safe-lifetime shape the
// comment above already established for Theme::Type::*() Fonts, applied to
// the thing that was actually missing it: cached HERE, as members of an
// object that is a by-value member of PluginForgeEditor
// (PluginEditor.h:398) and therefore destroyed well before static deinit --
// never a namespace-scope Typeface::Ptr, never a function-local static. Both
// would reopen the exact bug this file's header already documents
// (Theme.h:14-27): a cached Typeface outliving ScopedJuceInitialiser_GUI's
// teardown of JUCE's typeface cache, caught previously by
// EditorSessionTest's leak check.
class ForgeLookAndFeel : public juce::LookAndFeel_V4
{
public:
    ForgeLookAndFeel()
        : pirataOne       (juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::PirataOneRegular_ttf,
                                                                     (size_t) PluginForgeFonts::PirataOneRegular_ttfSize)),
          bigShouldersSemi(juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::BigShouldersDisplaySemiBold_ttf,
                                                                     (size_t) PluginForgeFonts::BigShouldersDisplaySemiBold_ttfSize)),
          workSans        (juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::WorkSansRegular_ttf,
                                                                     (size_t) PluginForgeFonts::WorkSansRegular_ttfSize)),
          workSansSemi    (juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::WorkSansSemiBold_ttf,
                                                                     (size_t) PluginForgeFonts::WorkSansSemiBold_ttfSize)),
          jetBrainsMono   (juce::Typeface::createSystemTypefaceFor (PluginForgeFonts::JetBrainsMonoRegular_ttf,
                                                                     (size_t) PluginForgeFonts::JetBrainsMonoRegular_ttfSize))
    {
        // UIColour order is windowBackground, widgetBackground, menuBackground,
        // outline, defaultText, defaultFill, highlightedText, highlightedFill,
        // menuText (juce_LookAndFeel_V4.h:46-56) -- position, not name, decides
        // which colour is which; the ColourScheme constructor is a bare
        // variadic pack with only a static_assert on the count
        // (juce_LookAndFeel_V4.h:58-65).
        //
        // ORANGE MEANS A VALUE. JUCE also uses the two fill slots for scrollbars,
        // selected text, the caret and the menu highlight, so those get the text
        // colours, and the slider colours are set by name below.
        //
        // highlightedText stays Theme::background (dark) wherever text
        // sits on top of highlightedFill (TextButton::textColourOnId, PopupMenu
        // highlighted text -- juce_LookAndFeel_V4.cpp:1338,1374); dark-on-#7aa2f7
        // is a stronger pairing than it was on the old pink.
        setColourScheme ({
            Theme::background,  // windowBackground
            Theme::surface,     // widgetBackground
            Theme::surface,     // menuBackground
            Theme::outline,     // outline
            Theme::textPrimary, // defaultText
            Theme::textSecondary, // defaultFill   -- scrollbar, caret, selected text
            Theme::background,  // highlightedText
            Theme::textPrimary, // highlightedFill -- the menu item under the mouse
            Theme::textPrimary  // menuText
        });

        setColour (juce::Slider::thumbColourId,            Theme::accent);
        setColour (juce::Slider::trackColourId,            Theme::accent);
        setColour (juce::Slider::rotarySliderFillColourId, Theme::accent);
        // Selected text sits on a see-through grey, not on the menus' solid cream.
        setColour (juce::TextEditor::highlightedTextColourId, Theme::textPrimary);
        // JUCE gives a focused field the same outline as any other.
        setColour (juce::TextEditor::focusedOutlineColourId, Theme::textPrimary);
        setColour (juce::ComboBox::focusedOutlineColourId,   Theme::textPrimary);
    }

    // Routes every TextButton (the shell's own, and the Faust NumEntry
    // +/- buttons createSliderButton hands back unmodified) onto Theme's type
    // scale instead of LookAndFeel_V4's un-themed default
    // (juce_LookAndFeel_V4.cpp:276-279).
    juce::Font getTextButtonFont (juce::TextButton&, int) override
    {
        return resolveFont (Theme::Type::label());
    }

    juce::Font getComboBoxFont (juce::ComboBox&) override  { return resolveFont (Theme::Type::body()); }
    juce::Font getPopupMenuFont() override                 { return resolveFont (Theme::Type::body()); }

    // A label that never chose a font would draw in whatever sans the system has.
    // Every other label keeps its own.
    juce::Font getLabelFont (juce::Label& label) override
    {
        const auto f = label.getFont();
        return f.getTypefaceName() == juce::Font::getDefaultSansSerifFontName()
             ? resolveFont (Theme::Type::body()) : f;
    }

    // Base implementation (LookAndFeel_V2::createSliderTextBox,
    // juce_LookAndFeel_V2.cpp:1607-1629) already wires every colour through
    // findColour(), which the ColourScheme above now supplies correctly --
    // only the font was missing.
    juce::Label* createSliderTextBox (juce::Slider& slider) override
    {
        auto* l = juce::LookAndFeel_V2::createSliderTextBox (slider);
        l->setFont (resolveFont (Theme::Type::caption()));
        return l;
    }

    // Dispatch by exact typeface name -- Theme::Type::*() constructs every
    // Font with one of these five names, so no style-flag interpretation
    // (bold/italic synthesis) is needed here: SemiBold is a real embedded
    // weight, not a faux-bolded Regular. Anything else (the platform default
    // sans JUCE requests for its own internals, e.g. AlertWindow, PopupMenu
    // measurement before this LookAndFeel is attached) falls through to the
    // base implementation.
    juce::Typeface::Ptr getTypefaceForFont (const juce::Font& font) override
    {
        const auto& name = font.getTypefaceName();

        if (name == "Pirata One")                     return pirataOne;
        if (name == "Big Shoulders Display SemiBold")  return bigShouldersSemi;
        if (name == "Work Sans SemiBold")              return workSansSemi;
        if (name == "Work Sans")                       return workSans;
        if (name == "JetBrains Mono")                  return jetBrainsMono;

        return LookAndFeel_V4::getTypefaceForFont (font);
    }

    // A3d (ADR-035 Step 3 cont'd): the arc-knob GEOMETRY, per
    // docs/design/incant-ui/GKnob.dc.html.
    // Ported formula-for-formula from that file's renderVals(): angle 0 is
    // top-centre, increasing clockwise (GKnob's own
    // `pt(a,r) = (cx + r*sin(a), cy - r*cos(a))`), which is the SAME
    // convention juce::Path::addCentredArc documents (JUCE 7.0.9,
    // juce_Path.h:462-464: "0 is the top-centre of the ellipse... clockwise"),
    // so `rotaryStartAngle`/`rotaryEndAngle` need no rotation offset to reuse
    // directly -- they already arrive in this convention from
    // ParamGridPanel.cpp's `setRotaryParameters(pi*1.2f, pi*2.8f)` call,
    // confirmed by reading that call site rather than assumed.
    //
    // It lived in GeneratedFaceLookAndFeel until 2026-12-24, so a patch without a
    // generated face got JUCE's knob: no centre fill, and a track painted in the
    // panel's own colour (juce_LookAndFeel_V4.cpp:1402), which is invisible.
    //
    // The default implementation also draws the thumb as a filled ELLIPSE at
    // the value angle (`g.fillEllipse`, juce_LookAndFeel_V4.cpp:1110-1111);
    // GKnob draws a 2px LINE from 34% radius to just inside the arc instead.
    // That geometry difference, not only the missing track colour, is why
    // this overrides the whole method rather than layering a recolour on top
    // of the inherited one.
    void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                          float sliderPos, float rotaryStartAngle, float rotaryEndAngle,
                          juce::Slider& slider) override
    {
        // Same 10px inset the default implementation uses
        // (juce_LookAndFeel_V4.cpp:1070) -- kept so a face knob occupies the
        // same footprint inside its cell as an un-faced one did.
        const auto bounds = juce::Rectangle<int>(x, y, width, height).toFloat().reduced(10.0f);
        const float diameter = juce::jmin(bounds.getWidth(), bounds.getHeight());
        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();

        // GKnob.dc.html's own words: "stroke 4px at 52px diameter, scale with
        // size" -- thickness is a proportion of diameter (4/52), not a fixed
        // 4px regardless of the control's own sm/md/lg size, clamped to a
        // sane range so a very small or very large knob never gets a
        // hairline-thin or track-swallowing stroke.
        const float strokeW = juce::jlimit(2.0f, 6.0f, diameter * (4.0f / 52.0f));
        const float r = diameter / 2.0f - strokeW / 2.0f - 1.0f;

        const float toAngle = rotaryStartAngle + sliderPos * (rotaryEndAngle - rotaryStartAngle);

        juce::Path track;
        track.addCentredArc(cx, cy, r, r, 0.0f, rotaryStartAngle, rotaryEndAngle, true);
        g.setColour(trackColour);
        g.strokePath(track, juce::PathStrokeType(strokeW, juce::PathStrokeType::curved,
                                                  juce::PathStrokeType::rounded));

        if (slider.isEnabled())
        {
            const auto fill = slider.findColour(juce::Slider::rotarySliderFillColourId);

            // ADR-038 F1: ParamGridPanel::applyPresentation() tags a bipolar
            // control (its REAL Faust range straddles zero -- Detune, Pan)
            // with a "bipolarDetent" Component property: the NORMALISED
            // position of real zero on that control's own range
            // (-min/(max-min) -- never assumed to be 0.5, a symmetric range
            // is not guaranteed). See that call site's own comment for why
            // the tag exists at all rather than reading
            // slider.getMinimum()/getMaximum() here directly. Absent for a
            // unipolar control (NamedValueSet::operator[] on a missing key
            // returns a void var). The angle arithmetic itself lives in
            // GKnobGeometry.h, tested there without a JUCE dependency.
            const bool  hasDetent = slider.getProperties().contains("bipolarDetent");
            const float detent    = hasDetent ? (float) slider.getProperties()["bipolarDetent"] : 0.0f;
            const float arcStart =
                GKnobGeometry::arcStartAngle(hasDetent, detent, rotaryStartAngle, rotaryEndAngle);

            if (GKnobGeometry::arcHasFill(hasDetent, detent, sliderPos))
            {
                juce::Path value;
                value.addCentredArc(cx, cy, r, r, 0.0f, arcStart, toAngle, true);
                g.setColour(fill);
                g.strokePath(value, juce::PathStrokeType(strokeW, juce::PathStrokeType::curved,
                                                          juce::PathStrokeType::rounded));
            }

            // Pointer: a 2px line from 34% radius to just inside the arc
            // (GKnob.dc.html: `pt(a, r*0.34)` to `pt(a, r - w - 1)`).
            const auto atRadius = [&](float radius)
            {
                return juce::Point<float>(cx + radius * std::sin(toAngle),
                                          cy - radius * std::cos(toAngle));
            };
            g.setColour(fill);
            g.drawLine(juce::Line<float>(atRadius(r * 0.34f), atRadius(r - strokeW - 1.0f)), 2.0f);
        }
    }

    // JUCE's own, in this plugin's font (juce_LookAndFeel_V4.cpp:328 asks for the
    // system's).
    void drawToggleButton(juce::Graphics& g, juce::ToggleButton& button, bool highlighted, bool down) override
    {
        const float size = juce::jmin(15.0f, (float) button.getHeight() * 0.75f), tick = size * 1.1f;
        drawTickBox(g, button, 4.0f, ((float) button.getHeight() - tick) * 0.5f, tick, tick,
                    button.getToggleState(), button.isEnabled(), highlighted, down);
        g.setColour(button.findColour(juce::ToggleButton::textColourId).withMultipliedAlpha(button.isEnabled() ? 1.0f : 0.5f));
        g.setFont(resolveFont(Theme::Type::body().withHeight(size)));
        g.drawFittedText(button.getButtonText(),
                         button.getLocalBounds().withTrimmedLeft(juce::roundToInt(tick) + 10).withTrimmedRight(2),
                         juce::Justification::centredLeft, 10);
    }

    // The same idea for a straight slider: an outlined groove, and a fill that starts
    // at real zero when the control has one.
    void drawLinearSlider (juce::Graphics& g, int x, int y, int width, int height,
                           float sliderPos, float minSliderPos, float maxSliderPos,
                           const juce::Slider::SliderStyle style, juce::Slider& slider) override
    {
        if (style != juce::Slider::LinearHorizontal && style != juce::Slider::LinearVertical)
            return LookAndFeel_V4::drawLinearSlider (g, x, y, width, height, sliderPos,
                                                     minSliderPos, maxSliderPos, style, slider);

        const auto  area  = juce::Rectangle<int> (x, y, width, height).toFloat();
        const bool  flat  = style == juce::Slider::LinearHorizontal;
        const float zero  = slider.getProperties()["bipolarDetent"];   // 0 when absent
        const auto  point = [&] (float along) {
            return flat ? juce::Point<float> (along, area.getCentreY()) : juce::Point<float> (area.getCentreX(), along);
        };
        const auto line = [&] (float from, float to, juce::Colour colour, float thickness) {
            juce::Path p;
            p.startNewSubPath (point (from));
            p.lineTo (point (to));
            g.setColour (colour);
            g.strokePath (p, { thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
        };

        const float start = flat ? area.getX() : area.getBottom();
        const float end   = flat ? area.getRight() : area.getY();
        line (start, end, trackColour, 2.0f);
        line (start + zero * (end - start), sliderPos, slider.findColour (juce::Slider::trackColourId), 5.0f);

        const float thumb = (float) getSliderThumbRadius (slider);
        g.setColour (slider.findColour (juce::Slider::thumbColourId));
        g.fillEllipse (juce::Rectangle<float> (thumb, thumb).withCentre (point (sliderPos)));
    }

protected:
    juce::Colour trackColour = Theme::outline;   // the part of a range the value hasn't reached

private:
    juce::Typeface::Ptr pirataOne, bigShouldersSemi, workSans, workSansSemi, jetBrainsMono;

    // A name-based Theme::Type::*() Font is NOT enough to make the embedded
    // faces actually render -- see the free resolveThemeFont() below for why.
    // This member version is for the two overrides above, which already run
    // as virtuals ON this exact instance and so need no Component lookup.
    // Font(Typeface::Ptr) resets height to FontValues::defaultFontHeight
    // (juce_Font.cpp:223-230), so the caller's height is restored explicitly
    // rather than trusted to survive the round-trip.
    juce::Font resolveFont (const juce::Font& f)
    {
        return juce::Font (getTypefaceForFont (f)).withHeight (f.getHeight());
    }
};

// ── resolveThemeFont ─────────────────────────────────────────────────────────
// WHY THIS FUNCTION EXISTS. A name-based Font (every Theme::Type::*() token)
// is resolved to actual glyphs by Font::getTypefacePtr() at paint/measure
// time (juce_Font.cpp:268-136 via the SharedFontInternal cache), which calls
// a single PROCESS-GLOBAL function pointer set by whichever LookAndFeel was
// constructed first (juce_LookAndFeel.cpp:38-47) but always dispatched onto
// LookAndFeel::getDefaultLookAndFeel() -- i.e. Desktop::getInstance()'s
// default LookAndFeel (juce_LookAndFeel.cpp:29-31, 107-109) -- REGARDLESS of
// what Component::setLookAndFeel() attached to any given component's parent
// chain. This project deliberately never calls setDefaultLookAndFeel
// (process-global, unsafe when a plugin shares its process with other
// instances of itself -- see this file's own header comment on
// installation), so ForgeLookAndFeel::getTypefaceForFont above is never
// reached through that path: every Theme::Type::*() Font silently fell back
// to the platform default until every consumption point started calling
// this instead.
//
// This sidesteps the global cache entirely: Font(Typeface::Ptr) attaches an
// already-resolved typeface directly to the Font object (juce_Font.cpp:223-
// 230), so getTypefacePtr() has nothing left to look up at paint time no
// matter which LookAndFeel is process-default.
//
// TIMING. c.getLookAndFeel() walks the Component::parentComponent chain and
// falls back to the process default the moment it runs out of ancestors
// (juce_Component.cpp:1832-1839) -- so this only resolves correctly once `c`
// is actually attached under PluginForgeEditor (whose lnf member is
// installed via setLookAndFeel(&lnf), not merely constructed). A handful of
// call sites set a Theme::Type::*() font from inside their OWN constructor,
// which for CodeEditorPanel/KeyboardPanel/PromptPanel runs during
// PluginForgeEditor's member-initialiser list -- before that panel is
// addAndMakeVisible()'d and before parentComponent exists. Those panels
// re-apply their fonts from a parentHierarchyChanged() override instead,
// which JUCE calls automatically the moment addChildComponent() sets
// parentComponent (juce_Component.cpp:1166-1187) -- by which point the walk
// above finds the real ForgeLookAndFeel. Call sites that already run at
// paint()/resized() time, or in response to a live event well after
// construction (e.g. ParamGridPanel::refreshParamKnobs()), need no such
// override -- the tree is already fully wired by the time they run.
inline juce::Font resolveThemeFont (const juce::Component& c, const juce::Font& f)
{
    return juce::Font (c.getLookAndFeel().getTypefaceForFont (f)).withHeight (f.getHeight());
}

// The same, for a text box. It covers the hint shown while the box is empty too.
inline void applyThemeFont (juce::TextEditor& e, const juce::Font& f)
{
    e.applyFontToAllText (resolveThemeFont (e, f));
}
