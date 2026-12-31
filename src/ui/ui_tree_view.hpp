#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"
#include "ui/ui_scrollbar.hpp"

#include <cstdint>
#include <string>
#include <vector>

// Generic indented collapsible tree-view sidebar control (with icons, expand chevrons,
// optional pin badge, hover/selection highlight, and slim vertical scrollbar).
struct UiTreeRow {
    uint64_t nodeId = 0;
    std::string label;
    int depth = 0;
    int iconLayer = -1;
    bool hasChildren = false;
    bool expanded = false;
    bool isPinned = false;
    bool selected = false;
};

struct UiTreeHit {
    enum class Kind { None, ToggleExpand, Activate };
    Kind kind = Kind::None;
    int rowIndex = -1;
    uint64_t nodeId = 0;
};

UiTreeHit hitTestUiTreeView(
        const UiRect& paneRect,
        float dpiScale,
        float rowHeight,
        float scrollY,
        const std::vector<UiTreeRow>& rows,
        float px, float py);

void drawUiTreeView(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiRect& paneRect,
        float rowHeight,
        float scrollY,
        const std::vector<UiTreeRow>& rows,
        int hoveredRowIndex,
        const UiScrollbar& scrollbar,
        bool scrollbarDragging,
        UiScrollbarPart hoveredScrollbarPart);
