// ---------------------------------------------------------------------------
// ParamGridLayoutTest — ArchetypeLayout.h's section/control placement
// (host/Source/ArchetypeLayout.h), ADR-035 gap 4 / session 018 track A4.
//
// host/Source/ParamGridLayout.h has carried this exact warning since it was
// written: "This comment used to name host/tests/ParamGridLayoutTest.cpp as
// the test that did it; that file has never existed... Naming a test that
// does not exist is how this project has repeatedly mistaken a declared
// control for a running one." This file is what makes that sentence false.
//
// It tests ArchetypeLayout.h, not ParamGridLayout.h's own columnsFor/rowsFor
// (those remain covered only indirectly, per that header's comment, which
// this file does not change). ArchetypeLayout.h is the header this session's
// work actually adds, and it carries the same "no JUCE dependency" property
// ParamGridLayout.h does, for the same reason: exercisable without a live
// editor, a message thread or a compiled DSP.
//
// Header-only under test: one translation unit, no JUCE, no libfaust, no
// plugin sources.
//
// Run: ./ParamGridLayoutTest — exits 0 on success, 1 with a failure list.
// ---------------------------------------------------------------------------
#include "../Source/ArchetypeLayout.h"

#include <iostream>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace
{
int failures = 0;
int checks   = 0;

void expectTrue(bool cond, const std::string& what)
{
    ++checks;
    if (! cond)
    {
        ++failures;
        std::cerr << "FAIL  " << what << "\n";
    }
}

void expectEq(int actual, int expected, const std::string& what)
{
    ++checks;
    if (actual != expected)
    {
        ++failures;
        std::cerr << "FAIL  " << what << "\n"
                  << "      expected: " << expected << "\n"
                  << "      actual:   " << actual << "\n";
    }
}

using ArchetypeLayout::Rect;
using ArchetypeLayout::Result;
using ArchetypeLayout::SectionInput;

// Every rect this Result produced -- headings, controls AND visual regions --
// pairwise non-overlapping. A section heading overlapping its own or another
// section's controls, or two columns bleeding into each other, would both
// show up here; so would a VisualRegion (ADR-041 step 1) landing on top of a
// control it was supposed to be reserved space AWAY from.
void expectNoOverlaps(const Result& r, const std::string& label)
{
    std::vector<Rect> all = r.headings;
    for (const auto& c : r.controls)
        all.push_back(c.bounds);
    for (const auto& v : r.visuals)
        all.push_back(v.bounds);

    for (size_t i = 0; i < all.size(); ++i)
        for (size_t j = i + 1; j < all.size(); ++j)
        {
            ++checks;
            if (all[i].overlaps(all[j]))
            {
                ++failures;
                std::cerr << "FAIL  " << label << ": rect " << i << " overlaps rect " << j
                          << "  [" << all[i].x << "," << all[i].y << "," << all[i].w << "," << all[i].h
                          << "] vs ["
                          << all[j].x << "," << all[j].y << "," << all[j].w << "," << all[j].h << "]\n";
            }
        }
}

// Every control named by `sections` appears in r.controls EXACTLY once,
// under its own (section, index) — no control silently dropped, and none
// duplicated across two placements (which the overlap check alone would not
// catch if a duplicate landed at a different y).
void expectFullCoverage(const Result& r, const std::vector<SectionInput>& sections,
                         const std::string& label)
{
    int expectedTotal = 0;
    for (const auto& s : sections)
        expectedTotal += s.controlCount;
    expectEq(static_cast<int>(r.controls.size()), expectedTotal, label + ": total control count");

    std::set<std::pair<int, int>> seen;
    for (const auto& c : r.controls)
    {
        ++checks;
        const auto key = std::make_pair(c.section, c.index);
        if (seen.count(key) != 0)
        {
            ++failures;
            std::cerr << "FAIL  " << label << ": (section " << c.section << ", index " << c.index
                      << ") placed more than once\n";
        }
        seen.insert(key);

        if (c.section < 0 || c.section >= static_cast<int>(sections.size())
            || c.index < 0 || c.index >= sections[static_cast<size_t>(c.section)].controlCount)
        {
            ++failures;
            std::cerr << "FAIL  " << label << ": (section " << c.section << ", index " << c.index
                      << ") is out of range for its section\n";
        }
    }

    expectEq(static_cast<int>(seen.size()), expectedTotal, label + ": every control placed exactly once");
}

// A 6-param effect: two sections, matching a small pedal-shaped patch (e.g.
// Drive + Tone, three controls each).
std::vector<SectionInput> sixParamEffect()
{
    return { SectionInput{ 3, 1, {} }, SectionInput{ 3, 1, {} } };
}

// An 18-param synth: four sections of uneven size and span, modelled on the
// Velvet Drift / Coral Instrument mockups (Osc/Filter/Env/Fx, one section
// wider than the rest).
std::vector<SectionInput> eighteenParamSynth()
{
    return {
        SectionInput{ 4, 1, {} },   // Osc
        SectionInput{ 4, 2, {} },   // Filter -- the wide "lg" cutoff column
        SectionInput{ 5, 1, {} },   // Env
        SectionInput{ 5, 1, {} },   // Fx
    };
}

constexpr int kRowH = 95;    // ParamGridPanel::kCellH
constexpr int kHeadingH = 20; // ParamGridPanel::kHeadingH
constexpr int kGapH = 4;     // ParamGridPanel::kSectionGapH
constexpr int kWidth = 900;

// CORRECTED (fix/pedal-layout-packing): isSupported() and the second,
// ungeometried grid path it gated are both gone. layoutFor() is now TOTAL --
// "pedal", "utility", "", and any archetype name this build predates all
// resolve to row(), a real geometry, not a fallback a caller has to detect
// and special-case. This is what a real 4-param "pedal" generation used to
// hit: one section per parameter, x=0 for every control, a `size:"lg"`
// control's centre landing at a different x than its siblings.
void testLayoutForIsTotal()
{
    const auto sections = sixParamEffect();
    for (const std::string& archetype :
         { std::string("pedal"), std::string("utility"), std::string(""),
           std::string("some-future-archetype") })
    {
        const std::string label = "layoutFor/" + (archetype.empty() ? std::string("<empty>") : archetype);
        const auto r = ArchetypeLayout::layoutFor(archetype, sections, kWidth, kRowH, kHeadingH, kGapH);
        expectNoOverlaps(r, label);
        expectFullCoverage(r, sections, label);
    }

    // pedal (row -- sections stacked, one atop the other) and channel-strip
    // (columns -- sections side by side) must be genuinely different
    // geometries, not "pedal" silently aliasing onto columns(). For two
    // equal-shaped sections, row() stacks their heights serially while
    // columns() lets them share a y-origin side by side, so the two total
    // heights necessarily differ here.
    const auto viaPedal   = ArchetypeLayout::layoutFor("pedal", sections, kWidth, kRowH, kHeadingH, kGapH);
    const auto viaChannel = ArchetypeLayout::layoutFor("channel-strip", sections, kWidth, kRowH, kHeadingH, kGapH);
    expectTrue(viaPedal.contentHeight != viaChannel.contentHeight,
               "pedal (row, stacked) and channel-strip (columns, side by side) are different geometries");
}

// Every row of a section shares one y and one cell width, whatever the count.
void testRowPackingProperties()
{
    for (int n = 1; n <= 12; ++n)
    {
        std::vector<SectionInput> sections = { SectionInput{ n, 1, {} } };
        const std::string label = "row/n=" + std::to_string(n);
        const auto r = ArchetypeLayout::row(sections, kWidth, kRowH, kHeadingH, kGapH);
        expectNoOverlaps(r, label);
        expectFullCoverage(r, sections, label);

        std::map<int, std::vector<const ArchetypeLayout::PlacedControl*>> byY;
        for (const auto& c : r.controls)
            byY[c.bounds.y].push_back(&c);
        for (const auto& [y, rowControls] : byY)
        {
            const int w0 = rowControls.front()->bounds.w;
            for (const auto* c : rowControls)
            {
                expectEq(c->bounds.w, w0, label + ": every control in one row shares its width");
                expectEq(c->bounds.y, y, label + ": every control in one row shares its y");
            }
        }
    }
}

// size:"lg" == SectionInput::large[i] now means "this control renders alone
// on its own full-width row" -- replacing the old width-doubling
// (`w = cellW * (size=="lg"?2:1)` at the SAME x=0) that caused a live
// misalignment defect: JUCE centres a rotary slider within whatever bounds
// it is given, so the old double-width `lg` control's visual centre landed
// at a different x than every `md` sibling's.
void testLargeControlGetsItsOwnRow()
{
    std::vector<SectionInput> sections = { SectionInput{ 4, 1, { false, true, false, false } } };
    const auto r = ArchetypeLayout::row(sections, kWidth, kRowH, kHeadingH, kGapH);
    expectNoOverlaps(r, "large-control");
    expectFullCoverage(r, sections, "large-control");

    const ArchetypeLayout::PlacedControl* solo = nullptr;
    for (const auto& c : r.controls)
        if (c.index == 1)
            solo = &c;
    expectTrue(solo != nullptr, "large-control: index 1 was placed");
    if (solo != nullptr)
    {
        expectEq(solo->bounds.w, kWidth, "large-control: the lg control spans the full row width");
        for (const auto& c : r.controls)
            if (c.index != 1)
                expectTrue(c.bounds.y != solo->bounds.y,
                           "large-control: a packed control never shares the solo row's y");
    }
}

// columns()/split()/rail() pack a narrow region by control count, so their height
// must not depend on width. row(), the default, wraps by width instead: see below.
void testContentHeightIsWidthIndependent()
{
    const auto sections = eighteenParamSynth();
    for (const std::string& archetype :
         { std::string("synth-panel"), std::string("channel-strip"),
           std::string("tape-unit"), std::string("texture-field") })
    {
        const int h0    = ArchetypeLayout::layoutFor(archetype, sections, 0,    kRowH, kHeadingH, kGapH).contentHeight;
        const int h400  = ArchetypeLayout::layoutFor(archetype, sections, 400,  kRowH, kHeadingH, kGapH).contentHeight;
        const int h1200 = ArchetypeLayout::layoutFor(archetype, sections, 1200, kRowH, kHeadingH, kGapH).contentHeight;
        expectEq(h400,  h0, archetype + ": contentHeight independent of width (0 vs 400)");
        expectEq(h1200, h0, archetype + ": contentHeight independent of width (0 vs 1200)");
    }
}

// ADR-036 2a: the knob area spans the window and one column count serves every section.
void testLatticeUsesTheWidth()
{
    using ParamGridLayout::latticeColumns;
    expectEq(latticeColumns({ 4, 4 }, 700), 4, "4 fit in 700");
    expectEq(latticeColumns({ 4, 4 }, 1280), 4, "no more columns than controls");
    expectEq(latticeColumns({ 4, 4 }, 330), 2, "2 fit in 330");
    expectEq(latticeColumns({ 4 }, 100), 1, "never fewer than 1");
    expectEq(latticeColumns({ 5 }, 700), 3, "5 controls are 3 + 2, not 4 + 1");
    expectEq(latticeColumns({ 20 }, 5000), 5, "6 is the ceiling, and 5 needs no more rows");
    expectEq(latticeColumns({ 4 }, 700, ParamGridLayout::kMinSliderCellW), 2, "sliders need wider cells");
    expectEq(latticeColumns({ 8 }, 0), latticeColumns({ 8 }, ParamGridLayout::kReferenceWidth),
             "before the first layout, a typical width is assumed");
    expectEq(latticeColumns({}, 700), 1, "no sections");

    const auto sections = eighteenParamSynth();
    int previous = 1 << 30;
    for (int width : { 330, 672, 872, 1252 })
    {
        const auto r = ArchetypeLayout::row(sections, width, kRowH, kHeadingH, kGapH);
        const std::string label = "lattice/w=" + std::to_string(width);
        expectNoOverlaps(r, label);
        expectFullCoverage(r, sections, label);
        expectTrue(r.contentHeight <= previous, label + ": a wider window is never taller");
        previous = r.contentHeight;

        // Cells line up down the panel, including in a row that is not full.
        for (const auto& c : r.controls)
        {
            expectEq(c.bounds.w, r.controls.front().bounds.w, label + ": one cell width");
            expectEq(c.bounds.x % c.bounds.w, 0, label + ": on the lattice");
            expectTrue(c.bounds.w >= ParamGridLayout::kMinCellW, label + ": wide enough");
        }
    }
}

void testColumnsNoOverlapAndFullCoverage()
{
    for (const auto& [label, sections] :
         { std::pair{ std::string("6-param effect"), sixParamEffect() },
           std::pair{ std::string("18-param synth"), eighteenParamSynth() } })
    {
        const auto r = ArchetypeLayout::columns(sections, kWidth, kRowH, kHeadingH, kGapH);
        expectNoOverlaps(r, "columns/" + label);
        expectFullCoverage(r, sections, "columns/" + label);
        expectEq(static_cast<int>(r.headings.size()), static_cast<int>(sections.size()),
                  "columns/" + label + ": one heading per section");
    }
}

void testSplitNoOverlapAndFullCoverage()
{
    for (const auto& [label, sections] :
         { std::pair{ std::string("6-param effect"), sixParamEffect() },
           std::pair{ std::string("18-param synth"), eighteenParamSynth() } })
    {
        const auto r = ArchetypeLayout::split(sections, kWidth, kRowH, kHeadingH, kGapH);
        expectNoOverlaps(r, "split/" + label);
        expectFullCoverage(r, sections, "split/" + label);
    }
}

void testRailNoOverlapAndFullCoverage()
{
    for (const auto& [label, sections] :
         { std::pair{ std::string("6-param effect"), sixParamEffect() },
           std::pair{ std::string("18-param synth"), eighteenParamSynth() } })
    {
        const auto r = ArchetypeLayout::rail(sections, kWidth, kRowH, kHeadingH, kGapH);
        expectNoOverlaps(r, "rail/" + label);
        expectFullCoverage(r, sections, "rail/" + label);

        // The reserved display region is everything left of the rail -- every
        // rect this function produces must start at or to the right of it,
        // never inside it (rail() computes x = width - railW; nothing to its
        // left is ever a valid origin here).
        int minX = kWidth;
        for (const auto& c : r.controls)
            minX = std::min(minX, c.bounds.x);
        for (const auto& h : r.headings)
            minX = std::min(minX, h.x);
        expectTrue(minX > 0, "rail: a display region is reserved left of the rail column");

        // ADR-041 step 1: that reserved region is now an actual VisualRegion
        // in r.visuals, not just an inferable gap -- exactly one, spanning
        // x=0 to the rail column's own left edge, at the content's full
        // height (the "one height function" rule: the display region is not
        // a second, independent height source).
        expectEq(static_cast<int>(r.visuals.size()), 1, "rail/" + label + ": exactly one VisualRegion");
        if (r.visuals.size() == 1)
        {
            const auto& v = r.visuals[0];
            expectTrue(v.id == "display", "rail/" + label + ": VisualRegion is named \"display\"");
            expectEq(v.bounds.x, 0, "rail/" + label + ": VisualRegion starts at x=0");
            expectEq(v.bounds.w, minX, "rail/" + label + ": VisualRegion width matches the rail column's left edge");
            expectEq(v.bounds.h, r.contentHeight, "rail/" + label + ": VisualRegion height matches contentHeight");
        }
    }
}

// F3: split()/"tape-unit" now reserves a VisualRegion too (the mockup's
// reel/readout/selector strip, README.md §1c) -- rail() is no longer the
// only one. columns() and row() still have nothing analogous and must not
// silently start fabricating one.
void testOnlyRailAndSplitProduceAVisualRegion()
{
    const auto sections = eighteenParamSynth();
    expectTrue(ArchetypeLayout::columns(sections, kWidth, kRowH, kHeadingH, kGapH).visuals.empty(),
               "columns: no VisualRegion");
    expectTrue(ArchetypeLayout::row(sections, kWidth, kRowH, kHeadingH, kGapH).visuals.empty(),
               "row: no VisualRegion");

    const auto r = ArchetypeLayout::split(sections, kWidth, kRowH, kHeadingH, kGapH);
    expectEq(static_cast<int>(r.visuals.size()), 1, "split: exactly one VisualRegion");
    if (r.visuals.size() == 1)
    {
        const auto& v = r.visuals[0];
        expectTrue(v.id == "transport-display", "split: VisualRegion is named \"transport-display\"");
        expectEq(v.bounds.x, 0, "split: VisualRegion starts at x=0");
        expectEq(v.bounds.h, r.contentHeight, "split: VisualRegion height matches contentHeight");

        // Every control and heading must start at or right of the reserved
        // strip -- same property testRailNoOverlapAndFullCoverage asserts for
        // rail()'s own reserved region.
        int minX = kWidth;
        for (const auto& c : r.controls)
            minX = std::min(minX, c.bounds.x);
        for (const auto& h : r.headings)
            minX = std::min(minX, h.x);
        expectEq(v.bounds.w, minX, "split: VisualRegion width matches the control area's left edge");
    }
}

// F3: columns() no longer packs every column at its own independent
// density -- a column with fewer controls now spreads them across MORE rows
// so its total height approaches the tallest column's, rather than sitting
// visibly shorter (the defect columns()'s own header comment used to name:
// "Velvet Drift's OSC/FILTER/ENV/FX columns are visibly uneven").
void testColumnsBalanceHeight()
{
    // Four sections shaped like Velvet Drift: three small (3 controls each)
    // and one bigger (6 controls). At the OLD independent packing, each small
    // column packs at its own perRowFor(3,1)=2-per-row density (2 rows) while
    // the busy column needs perRowFor(6,1)=2-per-row (3 rows) -- visibly
    // uneven. These particular counts (3 vs 6, both span 1) are chosen so the
    // NEW target-rows redistribution divides EXACTLY -- ceil(3/3)=1 per row
    // across 3 rows for the small columns, matching the busy column's own 3
    // rows precisely -- so this test can assert equality rather than only
    // "closer than before", a stronger regression guard for the mechanism
    // even though it does not always divide this cleanly in general (see
    // columns()'s own comment).
    std::vector<SectionInput> sections = {
        SectionInput{ 3, 1, {} },   // Osc
        SectionInput{ 3, 1, {} },   // Filter
        SectionInput{ 3, 1, {} },   // Fx
        SectionInput{ 6, 1, {} },   // Env -- the busy column
    };
    const auto r = ArchetypeLayout::columns(sections, kWidth, kRowH, kHeadingH, kGapH);
    expectNoOverlaps(r, "columns/balance");
    expectFullCoverage(r, sections, "columns/balance");

    // Per-column content height = the y of that section's LAST control's
    // bottom edge, recovered from r.controls by section index.
    std::map<int, int> bottomBySection;
    for (const auto& c : r.controls)
        bottomBySection[c.section] = std::max(bottomBySection[c.section], c.bounds.y + c.bounds.h);

    expectEq(static_cast<int>(bottomBySection.size()), 4, "columns/balance: all four columns placed controls");
    if (bottomBySection.size() == 4)
    {
        const int busy = bottomBySection[3];
        for (int s = 0; s < 3; ++s)
            expectEq(bottomBySection[s], busy,
                     "columns/balance: small column " + std::to_string(s)
                         + " matches the busy column's height exactly");
    }

    // The mechanism must be a genuine change, not a no-op that happens to
    // pass the check above by coincidence: assert the OLD (targetRows=0)
    // behaviour on the same input would NOT have balanced, so this test
    // fails loudly if the redistribution is ever silently removed.
    Result unbalanced;
    unbalanced.headings.resize(sections.size());
    int yUnbalanced = 0;
    ArchetypeLayout::stackColumn(sections, { 0 }, 0, kWidth, kRowH, kHeadingH, kGapH, unbalanced, yUnbalanced);
    int yBusyUnbalanced = 0;
    ArchetypeLayout::stackColumn(sections, { 3 }, 0, kWidth, kRowH, kHeadingH, kGapH, unbalanced, yBusyUnbalanced);
    expectTrue(yUnbalanced != yBusyUnbalanced,
               "columns/balance: sanity -- the SAME sections at independent (targetRows=0) "
               "packing really do end up uneven, confirming the balance above is real");
}

void testLayoutForDispatchesConsistently()
{
    const auto sections = eighteenParamSynth();
    for (const std::string& archetype :
         { std::string("synth-panel"), std::string("channel-strip"),
           std::string("tape-unit"), std::string("texture-field") })
    {
        const auto viaDispatch = ArchetypeLayout::layoutFor(archetype, sections, kWidth, kRowH, kHeadingH, kGapH);
        expectNoOverlaps(viaDispatch, "layoutFor/" + archetype);
        expectFullCoverage(viaDispatch, sections, "layoutFor/" + archetype);
    }

    // synth-panel and channel-strip are the SAME geometry (both are
    // "sections become columns") -- layoutFor must route both to columns(),
    // not silently diverge for one of the two names ADR-035's README groups
    // together.
    const auto a = ArchetypeLayout::layoutFor("synth-panel", sections, kWidth, kRowH, kHeadingH, kGapH);
    const auto b = ArchetypeLayout::layoutFor("channel-strip", sections, kWidth, kRowH, kHeadingH, kGapH);
    expectEq(a.contentHeight, b.contentHeight, "synth-panel and channel-strip share one geometry");
}

void testSpanWidensColumn()
{
    // Two sections, one span 1 and one span 2, three controls each. The
    // span-2 section's column must be wider -- "a section's span widens its
    // column" (GENERATION_PLAN.md Gap 4) is the one property that
    // distinguishes columns() from a plain equal-width split.
    std::vector<SectionInput> sections = { SectionInput{ 3, 1, {} }, SectionInput{ 3, 2, {} } };
    const auto r = ArchetypeLayout::columns(sections, 900, kRowH, kHeadingH, kGapH);
    expectTrue(r.headings[1].w > r.headings[0].w,
               "columns: a span-2 section's column is wider than a span-1 section's");
    expectEq(r.headings[1].w, r.headings[0].w * 2,
              "columns: a span-2 column is exactly twice a span-1 column at equal base width");
}

void testEmptySectionsDoesNotCrash()
{
    std::vector<SectionInput> empty;
    for (const auto& archetype :
         { std::string("synth-panel"), std::string("tape-unit"), std::string("texture-field"),
           std::string("pedal") })
    {
        const auto r = ArchetypeLayout::layoutFor(archetype, empty, kWidth, kRowH, kHeadingH, kGapH);
        expectEq(static_cast<int>(r.headings.size()), 0, archetype + ": no sections, no headings");
        expectEq(static_cast<int>(r.controls.size()), 0, archetype + ": no sections, no controls");
        expectEq(r.contentHeight, 0, archetype + ": no sections, zero content height");
    }
}

void testNarrowWidthDegradesRailGracefully()
{
    // Below the [160,320] clamp floor, rail() must not produce a
    // negative-width display region or an empty rail -- it takes the whole
    // width instead (the same "degrade, never crash or go negative" posture
    // UiIr::parse() takes for a malformed field).
    std::vector<SectionInput> sections = { SectionInput{ 2, 1, {} } };
    const auto r = ArchetypeLayout::rail(sections, 100, kRowH, kHeadingH, kGapH);
    expectNoOverlaps(r, "rail/narrow-width");
    expectFullCoverage(r, sections, "rail/narrow-width");
    expectTrue(r.headings[0].x >= 0, "rail: narrow width never produces a negative x");
    expectTrue(r.headings[0].w <= 100, "rail: narrow width never widens past the available width");

    // ADR-041 step 1: the degraded case (rail takes the entire width, x=0)
    // must NOT produce a zero-width VisualRegion -- a reserved region with no
    // area is worse than no region at all.
    expectTrue(r.visuals.empty(), "rail: narrow width produces no VisualRegion, not a zero-width one");
}

} // namespace

int main()
{
    std::cout << "ParamGridLayoutTest — ArchetypeLayout.h (ADR-035 gap 4)\n";

    testLayoutForIsTotal();
    testColumnsNoOverlapAndFullCoverage();
    testSplitNoOverlapAndFullCoverage();
    testRailNoOverlapAndFullCoverage();
    testOnlyRailAndSplitProduceAVisualRegion();
    testLayoutForDispatchesConsistently();
    testSpanWidensColumn();
    testEmptySectionsDoesNotCrash();
    testNarrowWidthDegradesRailGracefully();
    testRowPackingProperties();
    testLargeControlGetsItsOwnRow();
    testContentHeightIsWidthIndependent();
    testLatticeUsesTheWidth();
    testColumnsBalanceHeight();

    std::cout << checks - failures << "/" << checks << " checks passed\n";

    if (failures != 0)
    {
        std::cerr << "\n" << failures << " FAILED\n";
        return 1;
    }

    std::cout << "PASS\n";
    return 0;
}
