#pragma once
#include <algorithm>
#include <vector>

// ── ParamGridLayout ─────────────────────────────────────────────────────────
// The deterministic grid arithmetic from docs/ui_design_plan.md §3, factored out
// of ParamGridPanel as free functions so it carries NO JUCE dependency and can
// be exercised without a live editor, message thread or compiled DSP.
//
// host/tests/ParamGridLayoutTest.cpp exercises it.
//
// Callers: ParamGridPanel (the ungrouped grid) and ArchetypeLayout::row() (sections).
namespace ParamGridLayout
{

// The knob area spans the whole window (ADR-036 2a), so its column count comes from
// width. kMinCellW is what a rotary, its name and its value box need. In
// sections the "Sliders" style uses the wider floor, so every track has room beside
// its value box. "Auto" keeps kMinCellW, where a track can be as short as 80 px.
inline constexpr int kMinCellW       = 160;
inline constexpr int kMinSliderCellW = 280;
inline constexpr int kMaxColumns     = 6;

// Used when the panel has not been given a width yet (0). The shell asks for a
// height before its first layout, and an answer for a typical window beats one for
// a zero-width window, which would be a single column.
inline constexpr int kReferenceWidth = 860;

// One column count shared by every section, so cells line up down the panel.
// Takes the count that needs the fewest rows, then the smallest such count, which
// widens the cells and avoids stranding one control on a last row (5 controls with
// room for 4 columns become 3 + 2, not 4 + 1).
inline int latticeColumns(const std::vector<int>& counts, int width, int minCellW = kMinCellW)
{
    const int w   = width > 0 ? width : kReferenceWidth;
    const int fit = std::clamp(w / std::max(1, minCellW), 1, kMaxColumns);

    int best = 1, bestRows = 0;
    for (int cols = 1; cols <= fit; ++cols)
    {
        int rows = 0;
        for (int n : counts)
            rows += n > 0 ? (n + cols - 1) / cols : 0;
        if (cols == 1 || rows < bestRows)
        {
            best     = cols;
            bestRows = rows;
        }
    }
    return best;
}

// The ungrouped grid: the same rule with a single section.
inline int columnsFor(int n, int width)
{
    return latticeColumns({ n }, width);
}

inline int rowsFor(int n, int width)
{
    if (n <= 0)
        return 0;
    const int cols = columnsFor(n, width);
    return (n + cols - 1) / cols;   // ceil(n / cols)
}

} // namespace ParamGridLayout
