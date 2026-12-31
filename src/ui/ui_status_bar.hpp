#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <string>

// Generic bottom status bar control (left/right status text + optional trailing "-" / "+" zoom controls).
struct UiStatusBarLayout {
    UiRect minusBtn;
    UiRect plusBtn;
};

UiStatusBarLayout computeUiStatusBarLayout(const UiRect& statusBar, float dpiScale);

void drawUiStatusBar(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiRect& statusBar,
        const UiStatusBarLayout& layout,
        const std::string& leftText,
        const std::string& rightText,
        bool minusHovered,
        bool plusHovered);
