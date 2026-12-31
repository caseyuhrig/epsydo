#include "ui/ui_tab_bar.hpp"

#include <algorithm>
#include <cmath>

UiTabBarLayout computeUiTabBarLayout(
        const UiRect& titleBar,
        const float dpiScale,
        const IUiTabModel& model) {
    UiTabBarLayout l;
    if (!titleBar.valid()) return l;
    const size_t tabCount = model.tabCount();

    // Window caption buttons (Min, Max, Close) at top-right of titleBar.
    const float capW = dip(46.0f, dpiScale);
    const float capH = dip(32.0f, dpiScale);
    l.btnClose = {titleBar.x1 - capW, titleBar.y0, titleBar.x1, titleBar.y0 + capH};
    l.btnMaximize = {l.btnClose.x0 - capW, titleBar.y0, l.btnClose.x0, titleBar.y0 + capH};
    l.btnMinimize = {l.btnMaximize.x0 - capW, titleBar.y0, l.btnMaximize.x0, titleBar.y0 + capH};

    // Tabs along top-left of titleBar (strictly constrained left of Min/Max/Close caption buttons).
    const float tabStartX = titleBar.x0 + dip(8.0f, dpiScale);
    const float tabTop = titleBar.y0 + dip(6.0f, dpiScale);
    const float tabBottom = titleBar.y1;
    const float newTabSize = dip(28.0f, dpiScale);
    const float plusGap = dip(4.0f, dpiScale);
    const float tabGap = dip(2.0f, dpiScale);
    const float minTabW = dip(36.0f, dpiScale);
    const float hardTabsRight = std::max(tabStartX, l.btnMinimize.x0 - newTabSize - plusGap - dip(8.0f, dpiScale));
    const float desiredTabsRight = l.btnMinimize.x0 - newTabSize - dip(48.0f, dpiScale);
    const float tabsRightLimit = (desiredTabsRight >= tabStartX + dip(72.0f, dpiScale))
            ? std::min(desiredTabsRight, hardTabsRight)
            : hardTabsRight;
    const size_t safeCount = std::max<size_t>(1, tabCount);
    const float availForTabs = std::max(0.0f, tabsRightLimit - tabStartX);
    const float rawTabW = (availForTabs - tabGap * static_cast<float>(safeCount - 1)) / static_cast<float>(safeCount);
    const float tabW = std::clamp(rawTabW, minTabW, dip(210.0f, dpiScale));

    float tx = tabStartX;
    l.tabRects.reserve(tabCount);
    l.tabCloseRects.reserve(tabCount);
    const float closeSz = dip(20.0f, dpiScale);
    const float closePad = dip(6.0f, dpiScale);
    for (size_t i = 0; i < tabCount; i++) {
        if (tx + minTabW > tabsRightLimit + 0.5f) break;
        const float x1 = std::min(tx + tabW, tabsRightLimit);
        if (x1 <= tx) break;
        const UiRect tr{tx, tabTop, x1, tabBottom};
        l.tabRects.push_back(tr);
        const float cy = (tr.y0 + tr.y1) * 0.5f;
        if (tr.width() >= closeSz + closePad * 2.0f) {
            l.tabCloseRects.push_back({
                tr.x1 - closeSz - closePad, cy - closeSz * 0.5f,
                tr.x1 - closePad, cy + closeSz * 0.5f
            });
        } else {
            l.tabCloseRects.push_back({});
        }
        tx = tr.x1 + tabGap;
    }

    const float plusCy = (tabTop + tabBottom) * 0.5f;
    const float plusX0 = std::min(tx + plusGap, tabsRightLimit + plusGap);
    if (plusX0 + newTabSize <= l.btnMinimize.x0 - dip(4.0f, dpiScale)) {
        l.newTabRect = {
            plusX0, plusCy - newTabSize * 0.5f,
            plusX0 + newTabSize, plusCy + newTabSize * 0.5f
        };
    }
    return l;
}

void drawUiTabBar(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiTabBarLayout& l,
        const IUiTabModel& model,
        const UiTabBarVisualState& state) {
    const float s = dpiScale;
    const float stroke1 = std::max(1.0f, std::round(1.1f * s));
    const float tabRad = dip(6.0f, s);
    const float iconSz = dip(16.0f, s);
    const size_t count = model.tabCount();

    auto drawTab = [&](const size_t i, const float offsetX, const bool lifted) {
        const bool isActive = model.tabActive(i);
        const int iconLayer = model.tabIconLayer(i);
        const std::string& title = model.tabTitle(i);
        const UiRect baseR = l.tabRects[i];
        const UiRect tr{baseR.x0 + offsetX, baseR.y0, baseR.x1 + offsetX, baseR.y1};
        const UiRect baseClose = l.tabCloseRects[i];
        const UiRect closeR{baseClose.x0 + offsetX, baseClose.y0, baseClose.x1 + offsetX, baseClose.y1};
        const bool tabHovered = (state.hoveredTabIndex == static_cast<int>(i)) ||
                                (state.hoveredCloseTabIndex == static_cast<int>(i));
        if (isActive || lifted) {
            mb.rect(tr.x0, tr.y0, tr.x1, tr.y1 + tabRad, theme.activeTabBg, tabRad);
            if (lifted) {
                mb.rect(tr.x0, tr.y0, tr.x1, tr.y1, theme.accent, tabRad, 1.0f);
            }
        } else if (tabHovered) {
            mb.rect(tr.x0, tr.y0, tr.x1, tr.y1 - dip(2.0f, s), theme.tabHoverBg, tabRad);
        } else if (i + 1 < count && !model.tabActive(i + 1)) {
            mb.rect(tr.x1, tr.y0 + dip(7.0f, s), tr.x1 + 1.0f, tr.y1 - dip(7.0f, s), theme.separator);
        }

        float textX = tr.x0 + dip(10.0f, s);
        const float cy = (tr.y0 + tr.y1) * 0.5f;
        if (iconLayer >= 0 && textX + iconSz <= tr.x1 - dip(4.0f, s)) {
            mb.iconQuad(textX, cy - iconSz * 0.5f, textX + iconSz, cy + iconSz * 0.5f, iconLayer);
            textX += iconSz + dip(7.0f, s);
        }
        const float labelRight = closeR.valid() ? (closeR.x0 - dip(4.0f, s)) : (tr.x1 - dip(4.0f, s));
        const float maxLabelW = std::max(0.0f, labelRight - textX);
        if (maxLabelW > dip(4.0f, s)) {
            const std::string label = font.truncateToWidth(title, UiFontSize::Regular, maxLabelW);
            mb.text(font, label, UiFontSize::Regular, textX, tr.y0, tr.height(), true,
                    isActive ? theme.textPrimary : theme.textSecondary, &tr);
        }

        if (closeR.valid()) {
            const bool closeHover = !lifted && (state.hoveredCloseTabIndex == static_cast<int>(i));
            if (closeHover) {
                mb.rect(closeR, theme.itemHover, dip(4.0f, s));
            }
            if (isActive || tabHovered || closeHover) {
                const float ccx = (closeR.x0 + closeR.x1) * 0.5f;
                const float ccy = (closeR.y0 + closeR.y1) * 0.5f;
                const ThemeColor col = closeHover ? theme.textPrimary : theme.iconMuted;
                if (font.hasIconFont()) {
                    mb.iconGlyph(font, 0xE8BB, dip(9.5f, s), ccx, ccy, col, &tr);
                } else {
                    mb.drawCloseX(ccx, ccy, dip(4.0f, s), stroke1, col);
                }
            }
        }
    };

    const int dragIdx = state.draggingTabIndex;
    for (size_t i = 0; i < count && i < l.tabRects.size(); i++) {
        if (static_cast<int>(i) == dragIdx) continue;
        drawTab(i, 0.0f, false);
    }
    if (dragIdx >= 0 && static_cast<size_t>(dragIdx) < count &&
        static_cast<size_t>(dragIdx) < l.tabRects.size()) {
        const UiRect& baseR = l.tabRects[static_cast<size_t>(dragIdx)];
        const float stripLeft = l.tabRects.front().x0;
        const float stripRight = l.tabRects.back().x1;
        const float minOff = stripLeft - baseR.x0;
        const float maxOff = std::max(minOff, stripRight - baseR.x1);
        const float clampedOffsetX = std::clamp(state.draggingTabOffsetX, minOff, maxOff);
        drawTab(static_cast<size_t>(dragIdx), clampedOffsetX,
                std::abs(clampedOffsetX) > dip(3.0f, s));
    }

    // "+" new tab button.
    if (l.newTabRect.valid()) {
        if (state.newTabHovered) {
            mb.rect(l.newTabRect, theme.itemHover, dip(4.0f, s));
        }
        const float px = (l.newTabRect.x0 + l.newTabRect.x1) * 0.5f;
        const float py = (l.newTabRect.y0 + l.newTabRect.y1) * 0.5f;
        if (font.hasIconFont()) {
            mb.iconGlyph(font, 0xE710, dip(12.0f, s), px, py, theme.iconDefault);
        } else {
            mb.drawPlus(px, py, dip(5.5f, s), stroke1, theme.iconDefault);
        }
    }

    // Window caption buttons (Min / Max / Close).
    auto drawCapBg = [&](const UiRect& br, const bool hovered, const bool pressed,
                         const ThemeColor hovCol, const ThemeColor pressCol) {
        if (pressed && hovered) mb.rect(br, pressCol);
        else if (hovered) mb.rect(br, hovCol);
    };
    drawCapBg(l.btnMinimize, state.minHovered, state.minPressed, theme.itemHover, theme.itemPressed);
    drawCapBg(l.btnMaximize, state.maxHovered, state.maxPressed, theme.itemHover, theme.itemPressed);
    drawCapBg(l.btnClose, state.closeHovered, state.closePressed, theme.closeHoverBg, theme.closePressedBg);

    {
        const float cx = (l.btnMinimize.x0 + l.btnMinimize.x1) * 0.5f;
        const float cy = (l.btnMinimize.y0 + l.btnMinimize.y1) * 0.5f;
        if (font.hasIconFont()) {
            mb.iconGlyph(font, 0xE921, dip(10.5f, s), cx, cy, theme.iconDefault);
        } else {
            mb.rect(cx - dip(5.0f, s), cy, cx + dip(5.0f, s), cy + stroke1, theme.iconDefault);
        }
    }
    {
        const float cx = (l.btnMaximize.x0 + l.btnMaximize.x1) * 0.5f;
        const float cy = (l.btnMaximize.y0 + l.btnMaximize.y1) * 0.5f;
        if (font.hasIconFont()) {
            mb.iconGlyph(font, state.maximized ? 0xE923 : 0xE922, dip(10.5f, s), cx, cy, theme.iconDefault);
        } else {
            const float half = dip(4.8f, s);
            if (state.maximized) {
                mb.rect(cx - half + dip(1.5f, s), cy - half - dip(1.5f, s),
                        cx + half + dip(1.5f, s), cy + half - dip(1.5f, s), theme.iconDefault, 0.0f, stroke1);
                mb.rect(cx - half - dip(1.0f, s), cy - half + dip(1.0f, s),
                        cx + half - dip(1.0f, s), cy + half + dip(1.0f, s), theme.titleBarBg);
                mb.rect(cx - half - dip(1.0f, s), cy - half + dip(1.0f, s),
                        cx + half - dip(1.0f, s), cy + half + dip(1.0f, s), theme.iconDefault, 0.0f, stroke1);
            } else {
                mb.rect(cx - half, cy - half, cx + half, cy + half, theme.iconDefault, 0.0f, stroke1);
            }
        }
    }
    {
        const float cx = (l.btnClose.x0 + l.btnClose.x1) * 0.5f;
        const float cy = (l.btnClose.y0 + l.btnClose.y1) * 0.5f;
        const ThemeColor closeCol = state.closeHovered ? ThemeColor{255, 255, 255, 255} : theme.iconDefault;
        if (font.hasIconFont()) {
            mb.iconGlyph(font, 0xE8BB, dip(10.5f, s), cx, cy, closeCol);
        } else {
            mb.drawCloseX(cx, cy, dip(4.8f, s), stroke1, closeCol);
        }
    }
}
