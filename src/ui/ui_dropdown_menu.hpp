#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <string>
#include <vector>

// Generic anchored popup dropdown menu control (supports checkmarks, radio dots,
// shortcut hints, separators, and an optional circular color swatch picker row).
struct UiDropdownItem {
    int actionId = 0;
    std::string label;
    std::string shortcut;
    UiRect rect;
    bool isSeparator = false;
    bool isColorRow = false;
    bool checked = false;
    bool radio = false;
    bool enabled = true;
};

struct UiDropdownLayout {
    UiRect rect;
    std::vector<UiDropdownItem> items;
    std::vector<UiRect> colorSwatchRects;
};

struct UiDropdownHit {
    enum class Kind { None, Item, ColorSwatch, Backdrop };
    Kind kind = Kind::None;
    int index = -1;
};

UiDropdownLayout computeUiDropdownLayout(
        const UiRect& anchorRect,
        int fbWidth, int fbHeight,
        float dpiScale,
        UiFontAtlas& font,
        std::vector<UiDropdownItem> items,
        float minWidthDip = 196.0f,
        int colorSwatchCount = 10);

UiDropdownHit hitTestUiDropdown(
        const UiDropdownLayout& layout,
        float px, float py);

void drawUiDropdownMenu(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiDropdownLayout& layout,
        int selectedColorIndex,
        const UiDropdownHit& hovered);
