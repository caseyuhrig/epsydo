#include "ui/ui_dropdown_menu.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

UiDropdownLayout computeUiDropdownLayout(
        const UiRect& anchorRect,
        const int fbWidth, const int fbHeight,
        const float dpiScale,
        UiFontAtlas& font,
        std::vector<UiDropdownItem> items,
        const float minWidthDip,
        const int colorSwatchCount) {
    UiDropdownLayout l;
    if (!anchorRect.valid() || items.empty()) return l;

    l.items = std::move(items);
    const float s = dpiScale;
    const float fw = static_cast<float>(fbWidth);
    const float fh = static_cast<float>(fbHeight);

    const float padOuter = dip(5.0f, s);
    const float itemH = dip(30.0f, s);
    const float sepH = dip(9.0f, s);
    const float colorRowH = dip(52.0f, s);
    const float leftMarkW = dip(26.0f, s);
    const float rightPad = dip(14.0f, s);
    const float shortcutGap = dip(24.0f, s);

    float menuW = dip(minWidthDip, s);
    float totalH = padOuter * 2.0f;
    for (const auto& it : l.items) {
        if (it.isSeparator) {
            totalH += sepH;
        } else if (it.isColorRow) {
            totalH += colorRowH;
        } else {
            totalH += itemH;
            const float lw = font.measureText(it.label, UiFontSize::Regular).width;
            const float sw = it.shortcut.empty() ? 0.0f
                    : (shortcutGap + font.measureText(it.shortcut, UiFontSize::Small).width);
            menuW = std::max(menuW, padOuter * 2.0f + leftMarkW + lw + sw + rightPad);
        }
    }
    menuW = std::min(menuW, std::max(dip(180.0f, s), fw - dip(24.0f, s)));

    float mx0 = anchorRect.x0;
    if (mx0 + menuW > fw - dip(10.0f, s)) {
        mx0 = std::max(dip(10.0f, s), fw - dip(10.0f, s) - menuW);
    }
    const float my0 = anchorRect.y1 + dip(4.0f, s);
    const float my1 = std::min(fh - dip(10.0f, s), my0 + totalH);
    l.rect = {std::round(mx0), std::round(my0), std::round(mx0 + menuW), std::round(my1)};

    float iy = l.rect.y0 + padOuter;
    for (auto& it : l.items) {
        if (it.isSeparator) {
            it.rect = {l.rect.x0 + dip(10.0f, s), iy, l.rect.x1 - dip(10.0f, s), iy + sepH};
            iy += sepH;
        } else if (it.isColorRow) {
            it.rect = {l.rect.x0 + padOuter, iy, l.rect.x1 - padOuter, iy + colorRowH};
            if (colorSwatchCount > 1) {
                const float swSz = dip(18.0f, s);
                const float innerX0 = it.rect.x0 + dip(10.0f, s);
                const float innerW = std::max(swSz * static_cast<float>(colorSwatchCount),
                        it.rect.width() - dip(20.0f, s));
                const float step = (innerW - swSz) / static_cast<float>(colorSwatchCount - 1);
                const float sy0 = it.rect.y0 + dip(24.0f, s);
                l.colorSwatchRects.resize(static_cast<size_t>(colorSwatchCount));
                for (int c = 0; c < colorSwatchCount; c++) {
                    const float sx = std::round(innerX0 + static_cast<float>(c) * step);
                    l.colorSwatchRects[static_cast<size_t>(c)] = {sx, sy0, sx + swSz, sy0 + swSz};
                }
            }
            iy += colorRowH;
        } else {
            it.rect = {l.rect.x0 + padOuter, iy, l.rect.x1 - padOuter, iy + itemH};
            iy += itemH;
        }
    }
    return l;
}

UiDropdownHit hitTestUiDropdown(
        const UiDropdownLayout& layout,
        const float px, const float py) {
    if (!layout.rect.valid() || !layout.rect.contains(px, py)) return {};
    for (size_t c = 0; c < layout.colorSwatchRects.size(); c++) {
        if (layout.colorSwatchRects[c].valid() && layout.colorSwatchRects[c].contains(px, py)) {
            return {UiDropdownHit::Kind::ColorSwatch, static_cast<int>(c)};
        }
    }
    for (size_t i = 0; i < layout.items.size(); i++) {
        const auto& it = layout.items[i];
        if (!it.isSeparator && !it.isColorRow && it.enabled && it.rect.contains(px, py)) {
            return {UiDropdownHit::Kind::Item, static_cast<int>(i)};
        }
    }
    return {UiDropdownHit::Kind::Backdrop, -1};
}

void drawUiDropdownMenu(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiDropdownLayout& layout,
        const int selectedColorIndex,
        const UiDropdownHit& hovered) {
    if (!layout.rect.valid()) return;
    const float s = dpiScale;
    const float menuRad = dip(8.0f, s);
    const ThemeColor menuBg = theme.darkMode ? ThemeColor{38, 38, 42, 252} : ThemeColor{252, 252, 253, 252};
    const ThemeColor menuBorder = theme.darkMode ? ThemeColor{68, 68, 74, 255} : ThemeColor{210, 212, 218, 255};
    const ThemeColor itemHov = theme.darkMode ? ThemeColor{255, 255, 255, 18} : ThemeColor{0, 0, 0, 12};

    mb.softShadow(layout.rect, dip(2.0f, s), dip(6.0f, s), menuRad, dip(22.0f, s), {0, 0, 0, 125});
    mb.softShadow(layout.rect, dip(0.5f, s), dip(2.0f, s), menuRad, dip(7.0f, s), {0, 0, 0, 85});
    mb.rect(layout.rect, menuBg, menuRad);

    static constexpr ThemeColor kSwatchColors[10] = {
        {0, 0, 0, 0},          // 0: Any (hollow ring)
        {234, 67, 67, 255},    // 1: Red
        {244, 146, 48, 255},   // 2: Orange
        {242, 206, 56, 255},   // 3: Yellow
        {64, 196, 92, 255},    // 4: Green
        {48, 196, 214, 255},   // 5: Cyan
        {66, 135, 245, 255},   // 6: Blue
        {174, 106, 238, 255},  // 7: Purple
        {38, 40, 46, 255},     // 8: Dark
        {236, 238, 242, 255},  // 9: Light
    };

    for (size_t i = 0; i < layout.items.size(); i++) {
        const auto& it = layout.items[i];
        const UiRect itemClip{
            std::max(it.rect.x0, layout.rect.x0),
            std::max(it.rect.y0, layout.rect.y0),
            std::min(it.rect.x1, layout.rect.x1),
            std::min(it.rect.y1, layout.rect.y1)
        };
        if (!itemClip.valid()) continue;

        if (it.isSeparator) {
            const float sy = std::round((it.rect.y0 + it.rect.y1) * 0.5f);
            if (sy >= layout.rect.y0 && sy + 1.0f <= layout.rect.y1) {
                mb.rect(itemClip.x0, sy, itemClip.x1, sy + 1.0f, theme.separator);
            }
            continue;
        }
        if (it.isColorRow) {
            mb.text(font, it.label, UiFontSize::Small,
                    it.rect.x0 + dip(10.0f, s), it.rect.y0 + dip(4.0f, s), dip(16.0f, s), false,
                    theme.textSecondary, &itemClip);
            for (size_t c = 0; c < layout.colorSwatchRects.size() && c < 10; c++) {
                const UiRect& sr = layout.colorSwatchRects[c];
                if (!sr.valid() || sr.y0 >= layout.rect.y1 || sr.y1 <= layout.rect.y0 ||
                    sr.x0 >= layout.rect.x1 || sr.x1 <= layout.rect.x0) continue;
                const float rad = sr.width() * 0.5f;
                const bool isSel = (selectedColorIndex == static_cast<int>(c));
                const bool isHov = (hovered.kind == UiDropdownHit::Kind::ColorSwatch &&
                                    hovered.index == static_cast<int>(c));
                if (c == 0) {
                    mb.rectClipped(sr, isSel ? theme.accent : theme.iconMuted, layout.rect,
                            rad, std::max(1.3f, dip(1.5f, s)));
                    const float pad = dip(4.2f, s);
                    if (sr.y0 + pad >= layout.rect.y0 && sr.y1 - pad <= layout.rect.y1) {
                        mb.line(sr.x0 + pad, sr.y1 - pad, sr.x1 - pad, sr.y0 + pad,
                                std::max(1.2f, dip(1.3f, s)), isSel ? theme.accent : theme.iconMuted);
                    }
                } else {
                    mb.rectClipped(sr, kSwatchColors[c], layout.rect, rad);
                    const ThemeColor rim = isSel ? ThemeColor{255, 255, 255, 255}
                            : (isHov ? ThemeColor{215, 218, 224, 220} : ThemeColor{255, 255, 255, 45});
                    mb.rectClipped(sr, rim, layout.rect, rad,
                            isSel ? std::max(1.8f, dip(2.0f, s)) : 1.0f);
                }
            }
            continue;
        }
        const bool hov = it.enabled &&
                         hovered.kind == UiDropdownHit::Kind::Item &&
                         hovered.index == static_cast<int>(i);
        if (hov) {
            mb.rectClipped(it.rect, itemHov, layout.rect, dip(4.0f, s));
        }
        const float cy = (it.rect.y0 + it.rect.y1) * 0.5f;
        const ThemeColor fg = it.enabled ? theme.textPrimary : theme.textDisabled;
        const float markCx = it.rect.x0 + dip(13.0f, s);
        if (it.checked) {
            if (it.radio) {
                const float dotR = dip(2.6f, s);
                mb.rectClipped(markCx - dotR, cy - dotR, markCx + dotR, cy + dotR,
                        theme.accent, layout.rect, dotR);
            } else if (font.hasIconFont()) {
                mb.iconGlyph(font, 0xE73E, dip(11.0f, s), markCx, cy, theme.accent, &itemClip);
            } else if (cy - dip(3.5f, s) >= layout.rect.y0 && cy + dip(3.5f, s) <= layout.rect.y1) {
                const float st = std::max(1.3f, dip(1.5f, s));
                mb.line(markCx - dip(4.0f, s), cy, markCx - dip(1.0f, s), cy + dip(3.0f, s), st, theme.accent);
                mb.line(markCx - dip(1.2f, s), cy + dip(3.0f, s), markCx + dip(4.2f, s), cy - dip(3.2f, s), st, theme.accent);
            }
        }
        const float textX = it.rect.x0 + dip(26.0f, s);
        mb.text(font, it.label, UiFontSize::Regular, textX, it.rect.y0, it.rect.height(), true, fg, &itemClip);
        if (!it.shortcut.empty()) {
            const float sw = font.measureText(it.shortcut, UiFontSize::Small).width;
            mb.text(font, it.shortcut, UiFontSize::Small,
                    it.rect.x1 - dip(10.0f, s) - sw, it.rect.y0, it.rect.height(), true,
                    it.enabled ? theme.textSecondary : theme.textDisabled, &itemClip);
        }
    }
    mb.rect(layout.rect, menuBorder, menuRad, 1.0f);
}
