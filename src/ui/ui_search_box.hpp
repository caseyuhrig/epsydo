#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"
#include "ui/ui_text_input.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

// Generic single-line search/filter box pill control (placeholder, selection highlight,
// blinking caret, clipboard/keyboard editing, magnifier icon, and clear "x" button).
constexpr float UI_SEARCH_PAD_LEFT_DIP = 11.0f;
constexpr float UI_SEARCH_PAD_RIGHT_DIP = 30.0f;
constexpr float UI_SEARCH_CARET_MARGIN_DIP = 4.0f;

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

    std::string placeholder;
    std::string focusedHint = "Type to filter...";
    UiRect clearRect;

    std::function<void(const std::string& text)> onTextChanged;
    std::function<void()> onFocusEntered;

    const std::string& text() const { return input_.text; }
    void setText(const std::string& value, bool notify = false);
    void clear(bool notify = false);
    void selectAll();
    void focusAndSelectAll(bool suppressNextSlash = false);

    bool isDragSelecting() const { return dragSelecting_; }
    bool isCaretVisibleNow() const;
    // Advances caret blink state; returns true and marks dirty if visibility toggled.
    bool tickCaretBlink();

    UiSearchBoxPart hitTestPart(float px, float py) const;
    platform::CursorShape cursorShape() const override;
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    void onMouseLeave() override;
    void onFocusGained() override;
    void onFocusLost() override;
    bool onKey(int key, int scancode, int action, int mods) override;
    bool onChar(uint32_t codepoint) override;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    size_t byteIndexForClientX(float clientX) const;
    void resetBlink();
    void notifyChanged();

    UiTextInput input_;
    bool clearHovered_ = false;
    bool dragSelecting_ = false;
    bool ignoreNextSlash_ = false;
    bool lastCaretVisible_ = false;
    std::chrono::steady_clock::time_point caretEpoch_{};
};
