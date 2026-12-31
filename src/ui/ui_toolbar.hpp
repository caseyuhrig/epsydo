#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstdint>
#include <string>
#include <vector>

// Generic horizontal command toolbar control (icon + label + optional dropdown chevron,
// vertical group separators, and right-aligned trailing buttons) plus icon-button drawing.
struct UiToolbarButtonSpec {
    int actionId = 0;
    std::string label;
    uint32_t fluentIcon = 0;
    bool active = false;
    bool enabled = true;
    bool hasChevron = false;
    bool alignRight = false;
    bool isSeparator = false;
};

struct UiToolbarButton {
    int actionId = 0;
    std::string label;
    uint32_t fluentIcon = 0;
    UiRect rect;
    bool active = false;
    bool enabled = true;
    bool hasChevron = false;
};

struct UiToolbarLayout {
    std::vector<UiToolbarButton> buttons;
    std::vector<float> separatorsX;
};

enum class UiFallbackIcon {
    None,
    ArrowLeft,
    ArrowRight,
    ArrowUp,
    Refresh,
};

UiToolbarLayout computeUiToolbarLayout(
        const UiRect& barRect,
        float dpiScale,
        UiFontAtlas& font,
        const std::vector<UiToolbarButtonSpec>& specs);

int hitTestUiToolbar(const UiToolbarLayout& layout, float px, float py);

void drawUiToolbar(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiRect& barRect,
        const UiToolbarLayout& layout,
        int hoveredButtonIndex);

void drawUiIconButton(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiRect& rect,
        bool enabled,
        bool hovered,
        uint32_t fluentIcon,
        UiFallbackIcon fallback);
