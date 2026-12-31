#include "ui/ui_toolbar.hpp"

#include <algorithm>
#include <cmath>

UiToolbarLayout computeUiToolbarLayout(
        const UiRect& barRect,
        const float dpiScale,
        UiFontAtlas& font,
        const std::vector<UiToolbarButtonSpec>& specs) {
    UiToolbarLayout l;
    if (!barRect.valid()) return l;

    const float s = dpiScale;
    const float btnH = dip(28.0f, s);
    const float cy = (barRect.y0 + barRect.y1) * 0.5f;
    const float padX = dip(10.0f, s);
    const float gap = dip(4.0f, s);
    const float iconPad = font.hasIconFont() ? dip(18.0f, s) : 0.0f;
    const float chevPad = dip(15.0f, s);

    auto measureBtnWidth = [&](const UiToolbarButtonSpec& sp) -> float {
        const float textW = font.measureText(sp.label, UiFontSize::Regular).width;
        return dip(18.0f, s) + (sp.fluentIcon != 0 ? iconPad : 0.0f) + textW + (sp.hasChevron ? chevPad : 0.0f);
    };

    // Reserve right-side space for any right-aligned buttons so left-aligned buttons stay clear of them.
    float rightReserve = padX;
    bool hasRightButtons = false;
    for (const auto& sp : specs) {
        if (!sp.isSeparator && sp.alignRight) {
            rightReserve += measureBtnWidth(sp) + gap;
            hasRightButtons = true;
        }
    }
    const float leftMaxX = hasRightButtons
            ? (barRect.x1 - rightReserve - dip(6.0f, s))
            : (barRect.x1 - padX);

    float cx = barRect.x0 + padX;
    for (const auto& sp : specs) {
        if (sp.alignRight) continue;
        if (sp.isSeparator) {
            if (cx + dip(12.0f, s) > leftMaxX) continue;
            cx += dip(3.0f, s);
            l.separatorsX.push_back(std::round(cx));
            cx += dip(7.0f, s);
            continue;
        }
        const float w = measureBtnWidth(sp);
        if (cx + w > leftMaxX) continue;
        l.buttons.push_back({
            sp.actionId, sp.label, sp.fluentIcon,
            {cx, cy - btnH * 0.5f, cx + w, cy + btnH * 0.5f},
            sp.active, sp.enabled, sp.hasChevron
        });
        cx += w + gap;
    }

    // Place right-aligned buttons from right edge inward if they fit without overlapping left buttons.
    float rx = barRect.x1 - padX;
    for (auto it = specs.rbegin(); it != specs.rend(); ++it) {
        const auto& sp = *it;
        if (sp.isSeparator || !sp.alignRight) continue;
        const float w = measureBtnWidth(sp);
        if (rx - w <= cx) break;
        l.buttons.push_back({
            sp.actionId, sp.label, sp.fluentIcon,
            {rx - w, cy - btnH * 0.5f, rx, cy + btnH * 0.5f},
            sp.active, sp.enabled, sp.hasChevron
        });
        rx -= w + gap;
    }

    return l;
}

int hitTestUiToolbar(const UiToolbarLayout& layout, const float px, const float py) {
    for (size_t i = 0; i < layout.buttons.size(); i++) {
        if (layout.buttons[i].enabled && layout.buttons[i].rect.contains(px, py)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void drawUiToolbar(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiRect& barRect,
        const UiToolbarLayout& layout,
        const int hoveredButtonIndex) {
    if (!barRect.valid()) return;
    const float s = dpiScale;
    const float stroke1 = std::max(1.0f, std::round(1.1f * s));

    for (const float sx : layout.separatorsX) {
        mb.rect(sx, barRect.y0 + dip(10.0f, s), sx + 1.0f, barRect.y1 - dip(10.0f, s), theme.separator);
    }

    for (size_t i = 0; i < layout.buttons.size(); i++) {
        const auto& btn = layout.buttons[i];
        const bool hov = btn.enabled && hoveredButtonIndex == static_cast<int>(i);
        if (btn.active) {
            mb.rect(btn.rect, theme.itemSelected, dip(4.0f, s));
        } else if (hov) {
            mb.rect(btn.rect, theme.itemHover, dip(4.0f, s));
        }
        const ThemeColor tc = !btn.enabled ? theme.textDisabled : theme.textPrimary;
        const ThemeColor ic = !btn.enabled ? theme.textDisabled
                : (btn.active ? theme.accent : theme.iconDefault);
        float tx = btn.rect.x0 + dip(9.0f, s);
        const float btnCy = (btn.rect.y0 + btn.rect.y1) * 0.5f;
        if (btn.fluentIcon != 0 && font.hasIconFont()) {
            mb.iconGlyph(font, btn.fluentIcon, dip(13.5f, s), tx + dip(6.0f, s), btnCy, ic);
            tx += dip(18.0f, s);
        }
        mb.text(font, btn.label, UiFontSize::Regular,
                tx, btn.rect.y0, btn.rect.height(), true, tc, &btn.rect);
        if (btn.hasChevron) {
            const float chevCx = btn.rect.x1 - dip(10.0f, s);
            if (font.hasIconFont()) {
                mb.iconGlyph(font, 0xE70D, dip(8.5f, s), chevCx, btnCy + dip(0.5f, s),
                        btn.enabled ? theme.iconMuted : theme.textDisabled);
            } else {
                mb.drawChevronDown(chevCx, btnCy, dip(3.0f, s), stroke1,
                        btn.enabled ? theme.iconMuted : theme.textDisabled);
            }
        }
    }
}

void drawUiIconButton(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiRect& rect,
        const bool enabled,
        const bool hovered,
        const uint32_t fluentIcon,
        const UiFallbackIcon fallback) {
    if (!rect.valid()) return;
    const float s = dpiScale;
    const float stroke12 = std::max(1.2f, 1.35f * s);
    if (enabled && hovered) {
        mb.rect(rect, theme.itemHover, dip(4.0f, s));
    }
    const float cx = (rect.x0 + rect.x1) * 0.5f;
    const float cy = (rect.y0 + rect.y1) * 0.5f;
    const ThemeColor col = enabled ? theme.iconDefault : theme.textDisabled;
    if (font.hasIconFont() && fluentIcon != 0) {
        mb.iconGlyph(font, fluentIcon, dip(15.5f, s), cx, cy, col);
        return;
    }
    const float r = dip(7.0f, s);
    switch (fallback) {
        case UiFallbackIcon::ArrowLeft: mb.drawArrowLeft(cx, cy, r, stroke12, col); break;
        case UiFallbackIcon::ArrowRight: mb.drawArrowRight(cx, cy, r, stroke12, col); break;
        case UiFallbackIcon::ArrowUp: mb.drawArrowUp(cx, cy, r, stroke12, col); break;
        case UiFallbackIcon::Refresh: mb.drawRefresh(cx, cy, r, stroke12, col); break;
        case UiFallbackIcon::None: break;
    }
}
