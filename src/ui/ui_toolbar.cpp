#include "ui/ui_toolbar.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

void ToolbarLayout::computeExplicit(const LayoutContext& ctx) {
    toolbar_.buttons.clear();
    toolbar_.separatorsX.clear();
    if (!ctx.bounds.valid() || ctx.font == nullptr) return;

    const UiRect& barRect = ctx.bounds;
    const float s = ctx.dpiScale;
    const float btnH = dip(28.0f, s);
    const float cy = (barRect.y0 + barRect.y1) * 0.5f;
    const float padX = dip(10.0f, s);
    const float gap = dip(4.0f, s);
    const float iconPad = ctx.font->hasIconFont() ? dip(18.0f, s) : 0.0f;
    const float chevPad = dip(15.0f, s);

    auto measureBtnWidth = [&](const UiToolbarButtonSpec& sp) -> float {
        const float textW = ctx.font->measureText(sp.label, UiFontSize::Regular).width;
        return dip(18.0f, s) + (sp.icon != UiIcon::None ? iconPad : 0.0f) + textW + (sp.hasChevron ? chevPad : 0.0f);
    };

    float rightReserve = padX;
    bool hasRightButtons = false;
    for (const auto& sp : toolbar_.specs) {
        if (!sp.isSeparator && sp.alignRight) {
            rightReserve += measureBtnWidth(sp) + gap;
            hasRightButtons = true;
        }
    }
    const float leftMaxX = hasRightButtons
            ? (barRect.x1 - rightReserve - dip(6.0f, s))
            : (barRect.x1 - padX);

    float cx = barRect.x0 + padX;
    for (const auto& sp : toolbar_.specs) {
        if (sp.alignRight) continue;
        if (sp.isSeparator) {
            if (cx + dip(12.0f, s) > leftMaxX) continue;
            cx += dip(3.0f, s);
            toolbar_.separatorsX.push_back(std::round(cx));
            cx += dip(7.0f, s);
            continue;
        }
        const float w = measureBtnWidth(sp);
        if (cx + w > leftMaxX) continue;
        toolbar_.buttons.push_back({
            sp.actionId, sp.label, sp.icon,
            {cx, cy - btnH * 0.5f, cx + w, cy + btnH * 0.5f},
            sp.active, sp.enabled, sp.hasChevron
        });
        cx += w + gap;
    }

    float rx = barRect.x1 - padX;
    for (auto it = toolbar_.specs.rbegin(); it != toolbar_.specs.rend(); ++it) {
        const auto& sp = *it;
        if (sp.isSeparator || !sp.alignRight) continue;
        const float w = measureBtnWidth(sp);
        if (rx - w <= cx) break;
        toolbar_.buttons.push_back({
            sp.actionId, sp.label, sp.icon,
            {rx - w, cy - btnH * 0.5f, rx, cy + btnH * 0.5f},
            sp.active, sp.enabled, sp.hasChevron
        });
        rx -= w + gap;
    }
}

UiToolbar::UiToolbar() {
    setSizeHint({0.0f, 40.0f});
    setLayoutManager(std::make_unique<ToolbarLayout>(*this));
}

int UiToolbar::hitTestButton(const float px, const float py) const {
    if (!visible() || !bounds().valid()) return -1;
    for (size_t i = 0; i < buttons.size(); i++) {
        if (buttons[i].enabled && buttons[i].rect.contains(px, py)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

UiRect UiToolbar::buttonRectForAction(const int actionId) const {
    for (const auto& btn : buttons) {
        if (btn.actionId == actionId) return btn.rect;
    }
    return {};
}

void UiToolbar::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    const UiRect& barRect = bounds();
    if (!barRect.valid()) return;
    mb.rect(barRect, ctx.theme.commandBarBg);
    mb.rect(barRect.x0, barRect.y1 - 1.0f, barRect.x1, barRect.y1, ctx.theme.separator);
    const float s = ctx.dpiScale;

    for (const float sx : separatorsX) {
        mb.rect(sx, barRect.y0 + dip(10.0f, s), sx + 1.0f, barRect.y1 - dip(10.0f, s), ctx.theme.separator);
    }

    for (size_t i = 0; i < buttons.size(); i++) {
        const auto& btn = buttons[i];
        const bool hov = btn.enabled && hoveredIndex == static_cast<int>(i);
        if (btn.active) {
            mb.rect(btn.rect, ctx.theme.itemSelected, dip(4.0f, s));
        } else if (hov) {
            mb.rect(btn.rect, ctx.theme.itemHover, dip(4.0f, s));
        }
        const ThemeColor tc = !btn.enabled ? ctx.theme.textDisabled : ctx.theme.textPrimary;
        const ThemeColor ic = !btn.enabled ? ctx.theme.textDisabled
                : (btn.active ? ctx.theme.accent : ctx.theme.iconDefault);
        float tx = btn.rect.x0 + dip(9.0f, s);
        const float btnCy = (btn.rect.y0 + btn.rect.y1) * 0.5f;
        if (btn.icon != UiIcon::None && ctx.font.hasIconFont()) {
            drawUiIcon(mb, ctx.font, btn.icon, dip(13.5f, s), tx + dip(6.0f, s), btnCy, ic, s);
            tx += dip(18.0f, s);
        }
        mb.text(ctx.font, btn.label, UiFontSize::Regular,
                tx, btn.rect.y0, btn.rect.height(), true, tc, &btn.rect);
        if (btn.hasChevron) {
            const float chevCx = btn.rect.x1 - dip(10.0f, s);
            drawUiIcon(mb, ctx.font, UiIcon::ChevronDown, dip(8.5f, s), chevCx, btnCy + dip(0.5f, s),
                    btn.enabled ? ctx.theme.iconMuted : ctx.theme.textDisabled, s);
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
        const UiIcon icon) {
    if (!rect.valid()) return;
    const float s = dpiScale;
    if (enabled && hovered) {
        mb.rect(rect, theme.itemHover, dip(4.0f, s));
    }
    const float cx = (rect.x0 + rect.x1) * 0.5f;
    const float cy = (rect.y0 + rect.y1) * 0.5f;
    const ThemeColor col = enabled ? theme.iconDefault : theme.textDisabled;
    drawUiIcon(mb, font, icon, dip(15.5f, s), cx, cy, col, s);
}
