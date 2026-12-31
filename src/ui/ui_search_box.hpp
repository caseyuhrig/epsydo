#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstddef>
#include <string>

// Generic single-line search/filter box pill control (placeholder, selection highlight,
// blinking caret, magnifier icon, and clear "x" button).
constexpr float UI_SEARCH_PAD_LEFT_DIP = 11.0f;
constexpr float UI_SEARCH_PAD_RIGHT_DIP = 30.0f;
constexpr float UI_SEARCH_CARET_MARGIN_DIP = 4.0f;

struct UiSearchBoxView {
    std::string text;
    std::string placeholder;
    std::string focusedHint = "Type to filter...";
    bool focused = false;
    size_t caretPos = 0;
    size_t selAnchor = 0;
    bool caretVisible = true;
    bool clearHovered = false;
};

UiRect computeUiSearchClearRect(const UiRect& pillRect, float dpiScale, bool hasText);

void drawUiSearchBox(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiRect& pillRect,
        const UiRect& clearRect,
        const UiSearchBoxView& view);
