#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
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

enum class UiSearchBoxPart {
    None,
    Box,
    Clear,
};

class UiSearchBox;

class SearchBoxLayout final : public ExplicitLayout {
public:
    explicit SearchBoxLayout(UiSearchBox& box) : box_(box) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiSearchBox& box_;
};

class UiSearchBox : public UiControl {
public:
    UiSearchBox();
    ~UiSearchBox() override = default;

    UiSearchBoxView view;
    UiRect clearRect;

    UiSearchBoxPart hitTestPart(float px, float py) const;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;
};
