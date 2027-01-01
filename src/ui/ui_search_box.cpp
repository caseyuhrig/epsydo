#include "ui/ui_search_box.hpp"
#include "ui/ui_icons.hpp"
#include "ui/ui_text_input.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

void SearchBoxLayout::computeExplicit(const LayoutContext& ctx) {
    box_.clearRect = {};
    if (!ctx.bounds.valid() || box_.view.text.empty()) return;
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
}

UiSearchBoxPart UiSearchBox::hitTestPart(const float px, const float py) const {
    if (!visible() || !bounds().valid()) return UiSearchBoxPart::None;
    if (clearRect.valid() && clearRect.contains(px, py)) return UiSearchBoxPart::Clear;
    if (bounds().contains(px, py)) return UiSearchBoxPart::Box;
    return UiSearchBoxPart::None;
}

platform::CursorShape UiSearchBox::cursorShape() const {
    return dragSelecting_ ? platform::CursorShape::Arrow : platform::CursorShape::Hand;
}

bool UiSearchBox::onMouseMove(const float x, const float y) {
    if (dragSelecting_) {
        if (!platform::isPrimaryMouseButtonDown()) {
            dragSelecting_ = false;
            releasePointer();
            if (onPointerUp) onPointerUp();
            return true;
        }
        if (onPointerDrag) onPointerDrag(x);
        return true;
    }
    const bool nextClr = (hitTestPart(x, y) == UiSearchBoxPart::Clear);
    if (nextClr != view.clearHovered) {
        view.clearHovered = nextClr;
        markDirty();
    }
    return bounds().contains(x, y);
}

bool UiSearchBox::onMouseDown(const float x, const float y, const int button, const int mods) {
    if (button != 0) return false;
    const UiSearchBoxPart part = hitTestPart(x, y);
    if (part == UiSearchBoxPart::Clear) {
        if (onClearClicked) onClearClicked();
        return true;
    }
    if (part == UiSearchBoxPart::Box) {
        requestFocus();
        dragSelecting_ = true;
        capturePointer();
        if (onPointerDown) onPointerDown(x, (mods & 1 /*GLFW_MOD_SHIFT*/) != 0);
        return true;
    }
    return false;
}

bool UiSearchBox::onMouseUp(const float, const float, const int button, const int) {
    if (button == 0 && dragSelecting_) {
        dragSelecting_ = false;
        releasePointer();
        if (onPointerUp) onPointerUp();
        return true;
    }
    return false;
}

void UiSearchBox::onMouseLeave() {
    if (view.clearHovered) {
        view.clearHovered = false;
        markDirty();
    }
}

void UiSearchBox::onFocusLost() {
    if (dragSelecting_) {
        dragSelecting_ = false;
        releasePointer();
    }
    if (onFocusLostCb) onFocusLostCb();
}

bool UiSearchBox::onKey(const int key, const int scancode, const int action, const int mods) {
    return onKeyCb ? onKeyCb(key, scancode, action, mods) : false;
}

bool UiSearchBox::onChar(const uint32_t codepoint) {
    return onCharCb ? onCharCb(codepoint) : false;
}

void UiSearchBox::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    const UiRect& pillRect = bounds();
    if (!pillRect.valid()) return;
    const float s = ctx.dpiScale;
    const float stroke12 = std::max(1.1f, std::round(1.3f * s));
    const float pillRad = dip(5.0f, s);
    const ThemeColor pillBorder = view.focused ? ctx.theme.accent : ctx.theme.addressPillBorder;

    mb.rect(pillRect, ctx.theme.addressPillBg, pillRad);
    mb.rect(pillRect, pillBorder, pillRad, view.focused ? std::max(1.2f, dip(1.4f, s)) : 1.0f);

    const float textX = pillRect.x0 + dip(UI_SEARCH_PAD_LEFT_DIP, s);
    const float textRight = pillRect.x1 - dip(UI_SEARCH_PAD_RIGHT_DIP, s);
    const float availW = std::max(0.0f, textRight - textX);
    const UiRect textClip{textX, pillRect.y0 + 1.0f, std::max(textX, textRight), pillRect.y1 - 1.0f};

    if (view.text.empty() && !view.focused) {
        const std::string ph = ctx.font.truncateToWidth(view.placeholder, UiFontSize::Regular, availW);
        mb.text(ctx.font, ph, UiFontSize::Regular,
                textX, pillRect.y0, pillRect.height(),
                true, ctx.theme.textSecondary, &textClip);
    } else {
        const UiTextInput inputView{
            view.text,
            std::min(view.caretPos, view.text.size()),
            std::min(view.selAnchor, view.text.size()),
        };
        const float scrollX = inputView.computeScrollX(
                ctx.font, UiFontSize::Regular, availW, dip(UI_SEARCH_CARET_MARGIN_DIP, s));
        const float caretAdvance = ctx.font.measureWidth(
                inputView.text.substr(0, inputView.caretByte), UiFontSize::Regular);

        if (!inputView.text.empty()) {
            if (view.focused && inputView.hasSelection() && textClip.valid()) {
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
            const std::string hint = ctx.font.truncateToWidth(view.focusedHint, UiFontSize::Regular, availW);
            mb.text(ctx.font, hint, UiFontSize::Regular,
                    textX, pillRect.y0, pillRect.height(),
                    true, ctx.theme.textSecondary, &textClip);
        }
        if (view.focused && view.caretVisible && textClip.valid()) {
            const float caretX = std::clamp(textX + caretAdvance - scrollX, textX, textRight);
            const float caretH = std::min(pillRect.height() - dip(10.0f, s), ctx.font.lineHeight(UiFontSize::Regular));
            const float caretY0 = (pillRect.y0 + pillRect.y1 - caretH) * 0.5f;
            mb.rect(caretX, caretY0, caretX + std::max(1.2f, dip(1.4f, s)), caretY0 + caretH, ctx.theme.textPrimary);
        }
    }

    if (clearRect.valid()) {
        if (view.clearHovered) {
            mb.rect(clearRect, ctx.theme.itemHover, dip(4.0f, s));
        }
        const float xcx = (clearRect.x0 + clearRect.x1) * 0.5f;
        const float xcy = (clearRect.y0 + clearRect.y1) * 0.5f;
        mb.drawCloseX(xcx, xcy, dip(4.0f, s), stroke12, view.clearHovered ? ctx.theme.textPrimary : ctx.theme.iconMuted);
    } else {
        const float scx = pillRect.x1 - dip(16.0f, s);
        const float scy = (pillRect.y0 + pillRect.y1) * 0.5f;
        drawUiIcon(mb, ctx.font, UiIcon::Search, dip(13.5f, s), scx, scy,
                view.focused ? ctx.theme.accent : ctx.theme.iconMuted, s);
    }
}
