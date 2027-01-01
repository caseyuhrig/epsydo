#include "ui/ui_search_box.hpp"
#include "ui/ui_icons.hpp"
#include "ui/ui_window_host.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>

namespace {

std::string encodeUtf8Codepoint(const uint32_t codepoint) {
    std::string utf8;
    if (codepoint < 0x80u) {
        utf8.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800u) {
        utf8.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint < 0x10000u) {
        utf8.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint <= 0x10FFFFu) {
        utf8.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
    return utf8;
}

}  // namespace

void SearchBoxLayout::computeExplicit(const LayoutContext& ctx) {
    box_.clearRect = {};
    if (!ctx.bounds.valid() || box_.text().empty()) return;
    const float clrSz = dip(22.0f, ctx.dpiScale);
    const float cy = (ctx.bounds.y0 + ctx.bounds.y1) * 0.5f;
    box_.clearRect = {
        ctx.bounds.x1 - dip(5.0f, ctx.dpiScale) - clrSz,
        cy - clrSz * 0.5f,
        ctx.bounds.x1 - dip(5.0f, ctx.dpiScale),
        cy + clrSz * 0.5f
    };
}

UiSearchBox::UiSearchBox() {
    setFocusable(true);
    setLayoutManager(std::make_unique<SearchBoxLayout>(*this));
    caretEpoch_ = std::chrono::steady_clock::now();
}

void UiSearchBox::setText(const std::string& value, const bool notify) {
    const bool changed = (input_.text != value);
    input_.text = value;
    input_.clearSelectionTo(input_.text.size());
    resetBlink();
    markDirty();
    if (changed && notify) {
        notifyChanged();
    }
}

void UiSearchBox::clear(const bool notify) {
    const bool hadText = !input_.text.empty();
    input_.text.clear();
    input_.caretByte = 0;
    input_.selAnchorByte = 0;
    dragSelecting_ = false;
    resetBlink();
    markDirty();
    if (hadText && notify) {
        notifyChanged();
    }
}

void UiSearchBox::selectAll() {
    input_.selectAll();
    resetBlink();
    markDirty();
}

void UiSearchBox::focusAndSelectAll(const bool suppressNextSlash) {
    ignoreNextSlash_ = suppressNextSlash;
    requestFocus();
    input_.selectAll();
    resetBlink();
    markDirty();
}

void UiSearchBox::resetBlink() {
    caretEpoch_ = std::chrono::steady_clock::now();
    lastCaretVisible_ = true;
}

void UiSearchBox::notifyChanged() {
    if (onTextChanged) {
        onTextChanged(input_.text);
    }
}

bool UiSearchBox::isCaretVisibleNow() const {
    if (!focused()) return false;
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - caretEpoch_).count();
    return ((ms / 530) % 2) == 0;
}

bool UiSearchBox::tickCaretBlink() {
    const bool vis = isCaretVisibleNow();
    if (vis != lastCaretVisible_) {
        lastCaretVisible_ = vis;
        markDirty();
        return true;
    }
    return false;
}

size_t UiSearchBox::byteIndexForClientX(const float clientX) const {
    const UiRect& pill = bounds();
    if (!pill.valid() || windowHost() == nullptr) return input_.text.size();
    const float s = std::clamp(windowHost()->uiDpiScale(), 1.0f, 3.0f);
    const float textX = pill.x0 + dip(UI_SEARCH_PAD_LEFT_DIP, s);
    const float textRight = pill.x1 - dip(UI_SEARCH_PAD_RIGHT_DIP, s);
    const float availW = std::max(0.0f, textRight - textX);
    return input_.byteIndexForX(
            windowHost()->uiFontAtlas(), UiFontSize::Regular,
            textX, availW, dip(UI_SEARCH_CARET_MARGIN_DIP, s), clientX);
}

UiSearchBoxPart UiSearchBox::hitTestPart(const float px, const float py) const {
    if (!visible() || !bounds().valid()) return UiSearchBoxPart::None;
    if (clearRect.valid() && clearRect.contains(px, py)) return UiSearchBoxPart::Clear;
    if (bounds().contains(px, py)) return UiSearchBoxPart::Box;
    return UiSearchBoxPart::None;
}

platform::CursorShape UiSearchBox::cursorShape() const {
    if (clearHovered_ && !dragSelecting_) return platform::CursorShape::Hand;
    return platform::CursorShape::IBeam;
}

bool UiSearchBox::onMouseMove(const float x, const float y) {
    if (dragSelecting_) {
        if (!platform::isPrimaryMouseButtonDown()) {
            dragSelecting_ = false;
            releasePointer();
            markDirty();
            return true;
        }
        const size_t pos = byteIndexForClientX(x);
        if (pos != input_.caretByte) {
            input_.caretByte = pos;
            resetBlink();
            markDirty();
        }
        return true;
    }
    const bool nextClr = (hitTestPart(x, y) == UiSearchBoxPart::Clear);
    if (nextClr != clearHovered_) {
        clearHovered_ = nextClr;
        markDirty();
    }
    return bounds().contains(x, y);
}

bool UiSearchBox::onMouseDown(const float x, const float y, const int button, const int mods) {
    if (button != GLFW_MOUSE_BUTTON_LEFT) return false;
    const UiSearchBoxPart part = hitTestPart(x, y);
    if (part == UiSearchBoxPart::Clear) {
        clear(/*notify=*/true);
        return true;
    }
    if (part == UiSearchBoxPart::Box) {
        const bool wasFocused = focused();
        requestFocus();
        const size_t pos = byteIndexForClientX(x);
        if (wasFocused && (mods & GLFW_MOD_SHIFT) != 0) {
            input_.caretByte = pos;
        } else {
            input_.clearSelectionTo(pos);
        }
        dragSelecting_ = true;
        capturePointer();
        resetBlink();
        markDirty();
        return true;
    }
    return false;
}

bool UiSearchBox::onMouseUp(const float, const float, const int button, const int) {
    if (button == GLFW_MOUSE_BUTTON_LEFT && dragSelecting_) {
        dragSelecting_ = false;
        releasePointer();
        markDirty();
        return true;
    }
    return false;
}

void UiSearchBox::onMouseLeave() {
    if (clearHovered_) {
        clearHovered_ = false;
        markDirty();
    }
}

void UiSearchBox::onFocusGained() {
    resetBlink();
    if (onFocusEntered) onFocusEntered();
    markDirty();
}

void UiSearchBox::onFocusLost() {
    if (dragSelecting_) {
        dragSelecting_ = false;
        releasePointer();
    }
    ignoreNextSlash_ = false;
    lastCaretVisible_ = false;
    markDirty();
}

bool UiSearchBox::onKey(const int key, const int, const int action, const int mods) {
    if (!focused()) return false;
    if (action != GLFW_PRESS && action != GLFW_REPEAT) return true;

    const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
    const bool ctrlOnly = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    GLFWwindow* nativeWin = (windowHost() != nullptr) ? windowHost()->uiNativeWindow() : nullptr;

    if (action == GLFW_PRESS && key == GLFW_KEY_ESCAPE) {
        const bool hadText = !input_.text.empty();
        input_.text.clear();
        input_.caretByte = 0;
        input_.selAnchorByte = 0;
        dragSelecting_ = false;
        clearFocus();
        markDirty();
        if (hadText) notifyChanged();
        return true;
    }
    if (action == GLFW_PRESS && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)) {
        dragSelecting_ = false;
        clearFocus();
        markDirty();
        return true;
    }
    if ((action == GLFW_PRESS && ctrlOnly && key == GLFW_KEY_F) || (ctrlOnly && key == GLFW_KEY_A)) {
        selectAll();
        return true;
    }
    if (ctrlOnly && key == GLFW_KEY_C) {
        if (input_.hasSelection()) {
            platform::copyTextToClipboard(nativeWin, input_.selectedText());
        }
        return true;
    }
    if (ctrlOnly && key == GLFW_KEY_X) {
        if (input_.hasSelection()) {
            platform::copyTextToClipboard(nativeWin, input_.selectedText());
            if (input_.deleteSelection()) {
                resetBlink();
                markDirty();
                notifyChanged();
            }
        }
        return true;
    }
    if (ctrlOnly && key == GLFW_KEY_V) {
        if (nativeWin != nullptr) {
            if (const char* clip = glfwGetClipboardString(nativeWin); clip != nullptr && *clip != '\0') {
                std::string clean;
                for (const char* p = clip; *p != '\0'; ++p) {
                    if (*p == '\r' || *p == '\n') break;
                    clean.push_back(*p);
                }
                if (input_.insertUtf8(clean)) {
                    resetBlink();
                    markDirty();
                    notifyChanged();
                }
            }
        }
        return true;
    }
    if (key == GLFW_KEY_BACKSPACE) {
        if (input_.backspace()) {
            resetBlink();
            markDirty();
            notifyChanged();
        }
        return true;
    }
    if (key == GLFW_KEY_DELETE) {
        if (input_.deleteForward()) {
            resetBlink();
            markDirty();
            notifyChanged();
        }
        return true;
    }
    if (key == GLFW_KEY_LEFT) {
        input_.moveCaretLeft(shift);
        resetBlink();
        markDirty();
        return true;
    }
    if (key == GLFW_KEY_RIGHT) {
        input_.moveCaretRight(shift);
        resetBlink();
        markDirty();
        return true;
    }
    if (key == GLFW_KEY_HOME) {
        input_.moveCaretHome(shift);
        resetBlink();
        markDirty();
        return true;
    }
    if (key == GLFW_KEY_END) {
        input_.moveCaretEnd(shift);
        resetBlink();
        markDirty();
        return true;
    }
    // Consume all other keys while typing in the search box so single-letter hotkeys don't fire.
    return true;
}

bool UiSearchBox::onChar(const uint32_t codepoint) {
    if (!focused()) return false;
    if (codepoint < 32u || codepoint == 127u) return true;
    if (codepoint == '/' && std::exchange(ignoreNextSlash_, false)) {
        return true;
    }
    const std::string utf8 = encodeUtf8Codepoint(codepoint);
    if (!utf8.empty() && input_.insertUtf8(utf8)) {
        resetBlink();
        markDirty();
        notifyChanged();
    }
    return true;
}

void UiSearchBox::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    const UiRect& pillRect = bounds();
    if (!pillRect.valid()) return;
    const float s = ctx.dpiScale;
    const float stroke12 = std::max(1.1f, std::round(1.3f * s));
    const float pillRad = dip(5.0f, s);
    const bool isFocused = focused();
    const ThemeColor pillBorder = isFocused ? ctx.theme.accent : ctx.theme.addressPillBorder;

    mb.rect(pillRect, ctx.theme.addressPillBg, pillRad);
    mb.rect(pillRect, pillBorder, pillRad, isFocused ? std::max(1.2f, dip(1.4f, s)) : 1.0f);

    const float textX = pillRect.x0 + dip(UI_SEARCH_PAD_LEFT_DIP, s);
    const float textRight = pillRect.x1 - dip(UI_SEARCH_PAD_RIGHT_DIP, s);
    const float availW = std::max(0.0f, textRight - textX);
    const UiRect textClip{textX, pillRect.y0 + 1.0f, std::max(textX, textRight), pillRect.y1 - 1.0f};

    if (input_.text.empty() && !isFocused) {
        const std::string ph = ctx.font.truncateToWidth(placeholder, UiFontSize::Regular, availW);
        mb.text(ctx.font, ph, UiFontSize::Regular,
                textX, pillRect.y0, pillRect.height(),
                true, ctx.theme.textSecondary, &textClip);
    } else {
        const UiTextInput inputView{
            input_.text,
            std::min(input_.caretByte, input_.text.size()),
            std::min(input_.selAnchorByte, input_.text.size()),
        };
        const float scrollX = inputView.computeScrollX(
                ctx.font, UiFontSize::Regular, availW, dip(UI_SEARCH_CARET_MARGIN_DIP, s));
        const float caretAdvance = ctx.font.measureWidth(
                inputView.text.substr(0, inputView.caretByte), UiFontSize::Regular);

        if (!inputView.text.empty()) {
            if (isFocused && inputView.hasSelection() && textClip.valid()) {
                const float sx0 = textX + ctx.font.measureWidth(
                        inputView.text.substr(0, inputView.selMin()), UiFontSize::Regular) - scrollX;
                const float sx1 = textX + ctx.font.measureWidth(
                        inputView.text.substr(0, inputView.selMax()), UiFontSize::Regular) - scrollX;
                const float cx0 = std::clamp(sx0, textClip.x0, textClip.x1);
                const float cx1 = std::clamp(sx1, textClip.x0, textClip.x1);
                if (cx1 > cx0) {
                    const ThemeColor selBg = withAlphaScale(ctx.theme.accent, ctx.theme.darkMode ? 0.38f : 0.30f);
                    const float selH = std::min(pillRect.height() - dip(8.0f, s),
                            ctx.font.lineHeight(UiFontSize::Regular) + dip(2.0f, s));
                    const float selY0 = (pillRect.y0 + pillRect.y1 - selH) * 0.5f;
                    mb.rect(cx0, selY0, cx1, selY0 + selH, selBg, dip(2.0f, s));
                }
            }
            mb.text(ctx.font, inputView.text, UiFontSize::Regular,
                    textX - scrollX, pillRect.y0, pillRect.height(),
                    true, ctx.theme.textPrimary, &textClip);
        } else {
            const std::string hint = ctx.font.truncateToWidth(focusedHint, UiFontSize::Regular, availW);
            mb.text(ctx.font, hint, UiFontSize::Regular,
                    textX, pillRect.y0, pillRect.height(),
                    true, ctx.theme.textSecondary, &textClip);
        }
        if (isCaretVisibleNow() && textClip.valid()) {
            const float caretX = std::clamp(textX + caretAdvance - scrollX, textX, textRight);
            const float caretH = std::min(pillRect.height() - dip(10.0f, s), ctx.font.lineHeight(UiFontSize::Regular));
            const float caretY0 = (pillRect.y0 + pillRect.y1 - caretH) * 0.5f;
            mb.rect(caretX, caretY0, caretX + std::max(1.2f, dip(1.4f, s)), caretY0 + caretH, ctx.theme.textPrimary);
        }
    }

    if (clearRect.valid()) {
        if (clearHovered_) {
            mb.rect(clearRect, ctx.theme.itemHover, dip(4.0f, s));
        }
        const float xcx = (clearRect.x0 + clearRect.x1) * 0.5f;
        const float xcy = (clearRect.y0 + clearRect.y1) * 0.5f;
        mb.drawCloseX(xcx, xcy, dip(4.0f, s), stroke12, clearHovered_ ? ctx.theme.textPrimary : ctx.theme.iconMuted);
    } else {
        const float scx = pillRect.x1 - dip(16.0f, s);
        const float scy = (pillRect.y0 + pillRect.y1) * 0.5f;
        drawUiIcon(mb, ctx.font, UiIcon::Search, dip(13.5f, s), scx, scy,
                isFocused ? ctx.theme.accent : ctx.theme.iconMuted, s);
    }
}
