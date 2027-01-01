#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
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

    std::function<void()> onClearClicked;
    std::function<void(float x, bool shiftHeld)> onPointerDown;
    std::function<void(float x)> onPointerDrag;
    std::function<void()> onPointerUp;
    std::function<void()> onFocusLostCb;
    std::function<bool(int key, int scancode, int action, int mods)> onKeyCb;
    std::function<bool(uint32_t codepoint)> onCharCb;

    bool isDragSelecting() const { return dragSelecting_; }
    UiSearchBoxPart hitTestPart(float px, float py) const;
    platform::CursorShape cursorShape() const override;
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    void onMouseLeave() override;
    void onFocusLost() override;
    bool onKey(int key, int scancode, int action, int mods) override;
    bool onChar(uint32_t codepoint) override;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    bool dragSelecting_ = false;
};
