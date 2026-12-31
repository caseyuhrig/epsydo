#include "ui/ui_search_box.hpp"
#include "ui/ui_text_input.hpp"

#include <algorithm>
#include <cmath>

UiRect computeUiSearchClearRect(const UiRect& pillRect, const float dpiScale, const bool hasText) {
    if (!pillRect.valid() || !hasText) return {};
    const float clrSz = dip(22.0f, dpiScale);
    const float cy = (pillRect.y0 + pillRect.y1) * 0.5f;
    return {
        pillRect.x1 - dip(5.0f, dpiScale) - clrSz,
        cy - clrSz * 0.5f,
        pillRect.x1 - dip(5.0f, dpiScale),
        cy + clrSz * 0.5f
    };
}

void drawUiSearchBox(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiRect& pillRect,
        const UiRect& clearRect,
        const UiSearchBoxView& view) {
    if (!pillRect.valid()) return;
    const float s = dpiScale;
    const float stroke12 = std::max(1.1f, std::round(1.3f * s));
    const float pillRad = dip(5.0f, s);
    const ThemeColor pillBorder = view.focused ? theme.accent : theme.addressPillBorder;

    mb.rect(pillRect, theme.addressPillBg, pillRad);
    mb.rect(pillRect, pillBorder, pillRad, view.focused ? std::max(1.2f, dip(1.4f, s)) : 1.0f);

    const float textX = pillRect.x0 + dip(UI_SEARCH_PAD_LEFT_DIP, s);
    const float textRight = pillRect.x1 - dip(UI_SEARCH_PAD_RIGHT_DIP, s);
    const float availW = std::max(0.0f, textRight - textX);
    const UiRect textClip{textX, pillRect.y0 + 1.0f, std::max(textX, textRight), pillRect.y1 - 1.0f};

    if (view.text.empty() && !view.focused) {
        const std::string ph = font.truncateToWidth(view.placeholder, UiFontSize::Regular, availW);
        mb.text(font, ph, UiFontSize::Regular,
                textX, pillRect.y0, pillRect.height(),
                true, theme.textSecondary, &textClip);
    } else {
        const UiTextInput inputView{
            view.text,
            std::min(view.caretPos, view.text.size()),
            std::min(view.selAnchor, view.text.size()),
        };
        const float scrollX = inputView.computeScrollX(
                font, UiFontSize::Regular, availW, dip(UI_SEARCH_CARET_MARGIN_DIP, s));
        const float caretAdvance = font.measureWidth(
                inputView.text.substr(0, inputView.caretByte), UiFontSize::Regular);

        if (!inputView.text.empty()) {
            if (view.focused && inputView.hasSelection() && textClip.valid()) {
                const float sx0 = textX + font.measureWidth(
                        inputView.text.substr(0, inputView.selMin()), UiFontSize::Regular) - scrollX;
                const float sx1 = textX + font.measureWidth(
                        inputView.text.substr(0, inputView.selMax()), UiFontSize::Regular) - scrollX;
                const float cx0 = std::clamp(sx0, textClip.x0, textClip.x1);
                const float cx1 = std::clamp(sx1, textClip.x0, textClip.x1);
                if (cx1 > cx0) {
                    const ThemeColor selBg = withAlphaScale(theme.accent, theme.darkMode ? 0.38f : 0.30f);
                    const float selH = std::min(pillRect.height() - dip(8.0f, s),
                            font.lineHeight(UiFontSize::Regular) + dip(2.0f, s));
                    const float selY0 = (pillRect.y0 + pillRect.y1 - selH) * 0.5f;
                    mb.rect(cx0, selY0, cx1, selY0 + selH, selBg, dip(2.0f, s));
                }
            }
            mb.text(font, inputView.text, UiFontSize::Regular,
                    textX - scrollX, pillRect.y0, pillRect.height(),
                    true, theme.textPrimary, &textClip);
        } else {
            const std::string hint = font.truncateToWidth(view.focusedHint, UiFontSize::Regular, availW);
            mb.text(font, hint, UiFontSize::Regular,
                    textX, pillRect.y0, pillRect.height(),
                    true, theme.textSecondary, &textClip);
        }
        if (view.focused && view.caretVisible && textClip.valid()) {
            const float caretX = std::clamp(textX + caretAdvance - scrollX, textX, textRight);
            const float caretH = std::min(pillRect.height() - dip(10.0f, s), font.lineHeight(UiFontSize::Regular));
            const float caretY0 = (pillRect.y0 + pillRect.y1 - caretH) * 0.5f;
            mb.rect(caretX, caretY0, caretX + std::max(1.2f, dip(1.4f, s)), caretY0 + caretH, theme.textPrimary);
        }
    }

    if (clearRect.valid()) {
        if (view.clearHovered) {
            mb.rect(clearRect, theme.itemHover, dip(4.0f, s));
        }
        const float xcx = (clearRect.x0 + clearRect.x1) * 0.5f;
        const float xcy = (clearRect.y0 + clearRect.y1) * 0.5f;
        mb.drawCloseX(xcx, xcy, dip(4.0f, s), stroke12, view.clearHovered ? theme.textPrimary : theme.iconMuted);
    } else {
        const float scx = pillRect.x1 - dip(16.0f, s);
        const float scy = (pillRect.y0 + pillRect.y1) * 0.5f;
        if (font.hasIconFont()) {
            mb.iconGlyph(font, 0xE721, dip(13.5f, s), scx, scy, view.focused ? theme.accent : theme.iconMuted);
        } else {
            mb.drawMagnifier(scx, scy, dip(6.0f, s), stroke12, view.focused ? theme.accent : theme.iconMuted);
        }
    }
}
