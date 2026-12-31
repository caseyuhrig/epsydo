#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstddef>
#include <string>
#include <vector>

// Generic tabbed title bar control (tabs with close buttons, "+" new-tab button,
// drag-reorder preview, and standard window minimize/maximize/close caption buttons).
struct UiTabItem {
    std::string title;
    int iconLayer = -1;
    bool active = false;
};

struct UiTabBarLayout {
    std::vector<UiRect> tabRects;
    std::vector<UiRect> tabCloseRects;
    UiRect newTabRect;
    UiRect btnMinimize;
    UiRect btnMaximize;
    UiRect btnClose;
};

struct UiTabBarVisualState {
    bool maximized = false;
    int hoveredTabIndex = -1;
    int hoveredCloseTabIndex = -1;
    bool newTabHovered = false;
    bool minHovered = false;
    bool minPressed = false;
    bool maxHovered = false;
    bool maxPressed = false;
    bool closeHovered = false;
    bool closePressed = false;
    int draggingTabIndex = -1;
    float draggingTabOffsetX = 0.0f;
};

UiTabBarLayout computeUiTabBarLayout(
        const UiRect& titleBar,
        float dpiScale,
        size_t tabCount);

void drawUiTabBar(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiTabBarLayout& layout,
        const std::vector<UiTabItem>& tabs,
        const UiTabBarVisualState& state);
