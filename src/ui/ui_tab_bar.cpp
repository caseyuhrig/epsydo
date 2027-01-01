#include "ui/ui_tab_bar.hpp"
#include "ui/ui_icons.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

void TabBarLayout::computeExplicit(const LayoutContext& ctx) {
    tabBar_.tabRects.clear();
    tabBar_.tabCloseRects.clear();
    tabBar_.newTabRect = {};
    tabBar_.btnMinimize = {};
    tabBar_.btnMaximize = {};
    tabBar_.btnClose = {};
    if (!ctx.bounds.valid()) return;

    const UiRect& titleBar = ctx.bounds;
    const float dpiScale = ctx.dpiScale;
    const size_t tabCount = (tabBar_.model != nullptr) ? tabBar_.model->tabCount() : 0;

    // Window caption buttons (Min, Max, Close) at top-right of titleBar.
    const float capW = dip(46.0f, dpiScale);
    const float capH = dip(32.0f, dpiScale);
    tabBar_.btnClose = {titleBar.x1 - capW, titleBar.y0, titleBar.x1, titleBar.y0 + capH};
    tabBar_.btnMaximize = {tabBar_.btnClose.x0 - capW, titleBar.y0, tabBar_.btnClose.x0, titleBar.y0 + capH};
    tabBar_.btnMinimize = {tabBar_.btnMaximize.x0 - capW, titleBar.y0, tabBar_.btnMaximize.x0, titleBar.y0 + capH};

    // Tabs along top-left of titleBar (strictly constrained left of Min/Max/Close caption buttons).
    const float tabStartX = titleBar.x0 + dip(8.0f, dpiScale);
    const float tabTop = titleBar.y0 + dip(6.0f, dpiScale);
    const float tabBottom = titleBar.y1;
    const float newTabSize = dip(28.0f, dpiScale);
    const float plusGap = dip(4.0f, dpiScale);
    const float tabGap = dip(2.0f, dpiScale);
    const float minTabW = dip(36.0f, dpiScale);
    const float hardTabsRight = std::max(tabStartX, tabBar_.btnMinimize.x0 - newTabSize - plusGap - dip(8.0f, dpiScale));
    const float desiredTabsRight = tabBar_.btnMinimize.x0 - newTabSize - dip(48.0f, dpiScale);
    const float tabsRightLimit = (desiredTabsRight >= tabStartX + dip(72.0f, dpiScale))
            ? std::min(desiredTabsRight, hardTabsRight)
            : hardTabsRight;
    const size_t safeCount = std::max<size_t>(1, tabCount);
    const float availForTabs = std::max(0.0f, tabsRightLimit - tabStartX);
    const float rawTabW = (availForTabs - tabGap * static_cast<float>(safeCount - 1)) / static_cast<float>(safeCount);
    const float tabW = std::clamp(rawTabW, minTabW, dip(210.0f, dpiScale));

    float tx = tabStartX;
    tabBar_.tabRects.reserve(tabCount);
    tabBar_.tabCloseRects.reserve(tabCount);
    const float closeSz = dip(20.0f, dpiScale);
    const float closePad = dip(6.0f, dpiScale);
    for (size_t i = 0; i < tabCount; i++) {
        if (tx + minTabW > tabsRightLimit + 0.5f) break;
        const float x1 = std::min(tx + tabW, tabsRightLimit);
        if (x1 <= tx) break;
        const UiRect tr{tx, tabTop, x1, tabBottom};
        tabBar_.tabRects.push_back(tr);
        const float cy = (tr.y0 + tr.y1) * 0.5f;
        if (tr.width() >= closeSz + closePad * 2.0f) {
            tabBar_.tabCloseRects.push_back({
                tr.x1 - closeSz - closePad, cy - closeSz * 0.5f,
                tr.x1 - closePad, cy + closeSz * 0.5f
            });
        } else {
            tabBar_.tabCloseRects.push_back({});
        }
        tx = tr.x1 + tabGap;
    }

    const float plusCy = (tabTop + tabBottom) * 0.5f;
    const float plusX0 = std::min(tx + plusGap, tabsRightLimit + plusGap);
    if (plusX0 + newTabSize <= tabBar_.btnMinimize.x0 - dip(4.0f, dpiScale)) {
        tabBar_.newTabRect = {
            plusX0, plusCy - newTabSize * 0.5f,
            plusX0 + newTabSize, plusCy + newTabSize * 0.5f
        };
    }
}

UiTabBar::UiTabBar() {
    setSizeHint({0.0f, 38.0f});
    setLayoutManager(std::make_unique<TabBarLayout>(*this));
}

void UiTabBar::setTabDragActive(const bool active) {
    if (tabDragCaptured_ == active) return;
    tabDragCaptured_ = active;
    if (active) {
        capturePointer();
    } else {
        releasePointer();
    }
}

void UiTabBar::updateHoverFromHit(const UiTabBarHit& hit) {
    const int nextTab = (hit.kind == UiTabBarHit::Kind::Tab) ? hit.tabIndex : -1;
    const int nextCloseTab = (hit.kind == UiTabBarHit::Kind::TabClose) ? hit.tabIndex : -1;
    const bool nextNew = (hit.kind == UiTabBarHit::Kind::NewTab);
    const bool nextMin = (hit.kind == UiTabBarHit::Kind::Minimize);
    const bool nextMax = (hit.kind == UiTabBarHit::Kind::Maximize);
    const bool nextClose = (hit.kind == UiTabBarHit::Kind::Close);
    if (nextTab != visual.hoveredTabIndex ||
        nextCloseTab != visual.hoveredCloseTabIndex ||
        nextNew != visual.newTabHovered ||
        nextMin != visual.minHovered ||
        nextMax != visual.maxHovered ||
        nextClose != visual.closeHovered) {
        visual.hoveredTabIndex = nextTab;
        visual.hoveredCloseTabIndex = nextCloseTab;
        visual.newTabHovered = nextNew;
        visual.minHovered = nextMin;
        visual.maxHovered = nextMax;
        visual.closeHovered = nextClose;
        markDirty();
    }
}

platform::CursorShape UiTabBar::cursorShape() const {
    if (tabDragCaptured_) return platform::CursorShape::Hand;
    if (visual.hoveredTabIndex >= 0 || visual.hoveredCloseTabIndex >= 0 ||
        visual.newTabHovered || visual.minHovered || visual.maxHovered || visual.closeHovered) {
        return platform::CursorShape::Hand;
    }
    return platform::CursorShape::Arrow;
}

bool UiTabBar::onMouseMove(const float x, const float y) {
    if (tabDragCaptured_) {
        if (onTabDragMove) onTabDragMove(x, y);
        return true;
    }
    const UiTabBarHit hit = hitTestPart(x, y);
    updateHoverFromHit(hit);
    return hit.kind != UiTabBarHit::Kind::None;
}

bool UiTabBar::onMouseDown(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft && button != ui_input::kMouseMiddle) return false;
    const bool middle = (button == ui_input::kMouseMiddle);
    const UiTabBarHit hit = hitTestPart(x, y);
    if (hit.kind == UiTabBarHit::Kind::None || hit.kind == UiTabBarHit::Kind::DragArea) {
        return false;
    }
    if (hit.kind == UiTabBarHit::Kind::Tab && !middle) {
        if (onTabPressed) onTabPressed(hit.tabIndex, x, y);
        return true;
    }
    pressedHit_ = hit;
    pressedMiddle_ = middle;
    visual.minPressed = (!middle && hit.kind == UiTabBarHit::Kind::Minimize);
    visual.maxPressed = (!middle && hit.kind == UiTabBarHit::Kind::Maximize);
    visual.closePressed = (!middle && hit.kind == UiTabBarHit::Kind::Close);
    markDirty();
    return true;
}

bool UiTabBar::onMouseUp(const float x, const float y, const int button, const int) {
    if (button == ui_input::kMouseLeft && tabDragCaptured_) {
        if (onTabDragEnd) onTabDragEnd();
        return true;
    }
    const bool middle = (button == ui_input::kMouseMiddle);
    if ((button != ui_input::kMouseLeft && !middle) || pressedHit_.kind == UiTabBarHit::Kind::None || middle != pressedMiddle_) {
        return false;
    }
    const UiTabBarHit armed = pressedHit_;
    pressedHit_ = {};
    pressedMiddle_ = false;
    visual.minPressed = false;
    visual.maxPressed = false;
    visual.closePressed = false;
    markDirty();

    const UiTabBarHit release = hitTestPart(x, y);
    if (release.kind == armed.kind && release.tabIndex == armed.tabIndex) {
        switch (armed.kind) {
            case UiTabBarHit::Kind::Tab:
                if (middle && onTabMiddleClicked) onTabMiddleClicked(armed.tabIndex);
                break;
            case UiTabBarHit::Kind::TabClose:
                if (!middle && onTabCloseClicked) onTabCloseClicked(armed.tabIndex);
                break;
            case UiTabBarHit::Kind::NewTab:
                if (!middle && onNewTabClicked) onNewTabClicked();
                break;
            case UiTabBarHit::Kind::Minimize:
                if (!middle && onMinimizeClicked) onMinimizeClicked();
                break;
            case UiTabBarHit::Kind::Maximize:
                if (!middle && onMaximizeClicked) onMaximizeClicked();
                break;
            case UiTabBarHit::Kind::Close:
                if (!middle && onCloseClicked) onCloseClicked();
                break;
            default:
                break;
        }
    }
    return true;
}

void UiTabBar::onMouseLeave() {
    if (tabDragCaptured_) return;
    const bool hadState =
            visual.hoveredTabIndex != -1 || visual.hoveredCloseTabIndex != -1 ||
            visual.newTabHovered || visual.minHovered || visual.maxHovered || visual.closeHovered ||
            visual.minPressed || visual.maxPressed || visual.closePressed ||
            pressedHit_.kind != UiTabBarHit::Kind::None;
    if (hadState) {
        visual.hoveredTabIndex = -1;
        visual.hoveredCloseTabIndex = -1;
        visual.newTabHovered = false;
        visual.minHovered = false;
        visual.maxHovered = false;
        visual.closeHovered = false;
        visual.minPressed = false;
        visual.maxPressed = false;
        visual.closePressed = false;
        pressedHit_ = {};
        pressedMiddle_ = false;
        markDirty();
    }
}

UiTabBarHit UiTabBar::hitTestPart(const float px, const float py) const {
    if (!visible() || !bounds().valid() || !bounds().contains(px, py)) return {};
    if (btnClose.valid() && btnClose.contains(px, py)) return {UiTabBarHit::Kind::Close, -1};
    if (btnMaximize.valid() && btnMaximize.contains(px, py)) return {UiTabBarHit::Kind::Maximize, -1};
    if (btnMinimize.valid() && btnMinimize.contains(px, py)) return {UiTabBarHit::Kind::Minimize, -1};
    for (size_t i = 0; i < tabRects.size(); i++) {
        if (i < tabCloseRects.size() && tabCloseRects[i].valid() && tabCloseRects[i].contains(px, py)) {
            return {UiTabBarHit::Kind::TabClose, static_cast<int>(i)};
        }
        if (tabRects[i].contains(px, py)) {
            return {UiTabBarHit::Kind::Tab, static_cast<int>(i)};
        }
    }
    if (newTabRect.valid() && newTabRect.contains(px, py)) return {UiTabBarHit::Kind::NewTab, -1};
    return {UiTabBarHit::Kind::DragArea, -1};
}

void UiTabBar::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    if (!bounds().valid()) return;
    const ThemeColor barBg = visual.windowFocused ? ctx.theme.titleBarBg : ctx.theme.titleBarInactiveBg;
    mb.rect(bounds(), barBg);
    const float s = ctx.dpiScale;
    const float tabRad = dip(6.0f, s);
    const float iconSz = dip(16.0f, s);
    const size_t count = (model != nullptr) ? model->tabCount() : 0;

    auto drawTab = [&](const size_t i, const float offsetX, const bool lifted) {
        const bool isActive = model->tabActive(i);
        const int iconLayer = model->tabIconLayer(i);
        const std::string& title = model->tabTitle(i);
        const UiRect baseR = tabRects[i];
        const UiRect tr{baseR.x0 + offsetX, baseR.y0, baseR.x1 + offsetX, baseR.y1};
        const UiRect baseClose = tabCloseRects[i];
        const UiRect closeR{baseClose.x0 + offsetX, baseClose.y0, baseClose.x1 + offsetX, baseClose.y1};
        const bool tabHovered = (visual.hoveredTabIndex == static_cast<int>(i)) ||
                                (visual.hoveredCloseTabIndex == static_cast<int>(i));
        if (isActive || lifted) {
            mb.rect(tr.x0, tr.y0, tr.x1, tr.y1 + tabRad, ctx.theme.activeTabBg, tabRad);
            if (lifted) {
                mb.rect(tr.x0, tr.y0, tr.x1, tr.y1, ctx.theme.accent, tabRad, 1.0f);
            }
        } else if (tabHovered) {
            mb.rect(tr.x0, tr.y0, tr.x1, tr.y1 - dip(2.0f, s), ctx.theme.tabHoverBg, tabRad);
        } else if (i + 1 < count && !model->tabActive(i + 1)) {
            mb.rect(tr.x1, tr.y0 + dip(7.0f, s), tr.x1 + 1.0f, tr.y1 - dip(7.0f, s), ctx.theme.separator);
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
            const std::string label = ctx.font.truncateToWidth(title, UiFontSize::Regular, maxLabelW);
            mb.text(ctx.font, label, UiFontSize::Regular, textX, tr.y0, tr.height(), true,
                    isActive ? ctx.theme.textPrimary : ctx.theme.textSecondary, &tr);
        }

        if (closeR.valid()) {
            const bool closeHover = !lifted && (visual.hoveredCloseTabIndex == static_cast<int>(i));
            if (closeHover) {
                mb.rect(closeR, ctx.theme.itemHover, dip(4.0f, s));
            }
            if (isActive || tabHovered || closeHover) {
                const float ccx = (closeR.x0 + closeR.x1) * 0.5f;
                const float ccy = (closeR.y0 + closeR.y1) * 0.5f;
                const ThemeColor col = closeHover ? ctx.theme.textPrimary : ctx.theme.iconMuted;
                drawUiIcon(mb, ctx.font, UiIcon::Close, dip(9.5f, s), ccx, ccy, col, s, &tr);
            }
        }
    };

    const int dragIdx = visual.draggingTabIndex;
    for (size_t i = 0; i < count && i < tabRects.size(); i++) {
        if (static_cast<int>(i) == dragIdx) continue;
        drawTab(i, 0.0f, false);
    }
    if (dragIdx >= 0 && static_cast<size_t>(dragIdx) < count &&
        static_cast<size_t>(dragIdx) < tabRects.size()) {
        const UiRect& baseR = tabRects[static_cast<size_t>(dragIdx)];
        const float stripLeft = tabRects.front().x0;
        const float stripRight = tabRects.back().x1;
        const float minOff = stripLeft - baseR.x0;
        const float maxOff = std::max(minOff, stripRight - baseR.x1);
        const float clampedOffsetX = std::clamp(visual.draggingTabOffsetX, minOff, maxOff);
        drawTab(static_cast<size_t>(dragIdx), clampedOffsetX,
                std::abs(clampedOffsetX) > dip(3.0f, s));
    }

    // "+" new tab button.
    if (newTabRect.valid()) {
        if (visual.newTabHovered) {
            mb.rect(newTabRect, ctx.theme.itemHover, dip(4.0f, s));
        }
        const float px = (newTabRect.x0 + newTabRect.x1) * 0.5f;
        const float py = (newTabRect.y0 + newTabRect.y1) * 0.5f;
        drawUiIcon(mb, ctx.font, UiIcon::Add, dip(12.0f, s), px, py, ctx.theme.iconDefault, s);
    }

    // Window caption buttons (Min / Max / Close).
    auto drawCapBg = [&](const UiRect& br, const bool hovered, const bool pressed,
                         const ThemeColor hovCol, const ThemeColor pressCol) {
        if (pressed && hovered) mb.rect(br, pressCol);
        else if (hovered) mb.rect(br, hovCol);
    };
    drawCapBg(btnMinimize, visual.minHovered, visual.minPressed, ctx.theme.itemHover, ctx.theme.itemPressed);
    drawCapBg(btnMaximize, visual.maxHovered, visual.maxPressed, ctx.theme.itemHover, ctx.theme.itemPressed);
    drawCapBg(btnClose, visual.closeHovered, visual.closePressed, ctx.theme.closeHoverBg, ctx.theme.closePressedBg);

    drawUiIcon(mb, ctx.font, UiIcon::Minimize, dip(10.5f, s),
            (btnMinimize.x0 + btnMinimize.x1) * 0.5f, (btnMinimize.y0 + btnMinimize.y1) * 0.5f,
            ctx.theme.iconDefault, s);
    drawUiIcon(mb, ctx.font, visual.maximized ? UiIcon::Restore : UiIcon::Maximize, dip(10.5f, s),
            (btnMaximize.x0 + btnMaximize.x1) * 0.5f, (btnMaximize.y0 + btnMaximize.y1) * 0.5f,
            ctx.theme.iconDefault, s, nullptr, barBg);
    const ThemeColor closeCol = visual.closeHovered ? ThemeColor{255, 255, 255, 255} : ctx.theme.iconDefault;
    drawUiIcon(mb, ctx.font, UiIcon::Close, dip(10.5f, s),
            (btnClose.x0 + btnClose.x1) * 0.5f, (btnClose.y0 + btnClose.y1) * 0.5f,
            closeCol, s);
}
