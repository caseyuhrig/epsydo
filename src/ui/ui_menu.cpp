#include "ui/ui_menu.hpp"
#include "ui/ui_icons.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

void VulkanUiMenuRenderer::drawPanel(
        const UiMenuPanelLayout& panel,
        const std::vector<UiMenuItem>& items,
        const std::string& footerTag,
        const Theme& theme,
        const float s) {
    if (!panel.rect.valid()) return;

    const float menuRad = dip(8.0f, s);
    const ThemeColor menuBg = theme.darkMode ? ThemeColor{38, 38, 42, 252} : ThemeColor{252, 252, 253, 252};
    const ThemeColor menuBorder = theme.darkMode ? ThemeColor{68, 68, 74, 255} : ThemeColor{210, 212, 218, 255};
    const ThemeColor itemHoverBg = theme.darkMode ? ThemeColor{255, 255, 255, 20} : ThemeColor{0, 0, 0, 12};
    const ThemeColor sepColor = theme.darkMode ? ThemeColor{255, 255, 255, 22} : ThemeColor{0, 0, 0, 18};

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

    // Multi-layer Fluent elevation shadow.
    mb_.softShadow(panel.rect, dip(2.0f, s), dip(6.0f, s), menuRad, dip(22.0f, s), {0, 0, 0, 130});
    mb_.softShadow(panel.rect, dip(0.5f, s), dip(2.0f, s), menuRad, dip(7.0f, s), {0, 0, 0, 88});
    mb_.rect(panel.rect, menuBg, menuRad);

    for (size_t i = 0; i < items.size() && i < panel.itemRects.size(); i++) {
        const UiMenuItem& it = items[i];
        const UiRect& ir = panel.itemRects[i];
        const UiRect clip{
            std::max(ir.x0, panel.rect.x0),
            std::max(ir.y0, panel.rect.y0),
            std::min(ir.x1, panel.rect.x1),
            std::min(ir.y1, panel.rect.y1),
        };
        if (!clip.valid()) continue;

        if (it.isSeparator) {
            const float sy = std::round((ir.y0 + ir.y1) * 0.5f);
            if (sy >= panel.rect.y0 && sy + 1.0f <= panel.rect.y1) {
                mb_.rect(panel.rect.x0 + dip(1.0f, s), sy, panel.rect.x1 - dip(1.0f, s), sy + 1.0f, sepColor);
            }
            continue;
        }

        if (it.isColorSwatchRow) {
            mb_.text(font_, it.label, UiFontSize::Small,
                    ir.x0 + dip(10.0f, s), ir.y0 + dip(4.0f, s), dip(16.0f, s), false,
                    theme.textSecondary, &clip);
            for (size_t c = 0; c < panel.colorSwatchRects.size() && c < 10; c++) {
                const UiRect& sr = panel.colorSwatchRects[c];
                if (!sr.valid() || sr.y0 >= panel.rect.y1 || sr.y1 <= panel.rect.y0 ||
                    sr.x0 >= panel.rect.x1 || sr.x1 <= panel.rect.x0) {
                    continue;
                }
                const float rad = sr.width() * 0.5f;
                const bool isSel = (it.selectedColorIndex == static_cast<int>(c));
                const bool isHov = (panel.hoveredColorSwatch == static_cast<int>(c));
                if (c == 0) {
                    mb_.rectClipped(sr, isSel ? theme.accent : theme.iconMuted, panel.rect,
                            rad, std::max(1.3f, dip(1.5f, s)));
                    const float pad = dip(4.2f, s);
                    if (sr.y0 + pad >= panel.rect.y0 && sr.y1 - pad <= panel.rect.y1) {
                        mb_.line(sr.x0 + pad, sr.y1 - pad, sr.x1 - pad, sr.y0 + pad,
                                std::max(1.2f, dip(1.3f, s)), isSel ? theme.accent : theme.iconMuted);
                    }
                } else {
                    mb_.rectClipped(sr, kSwatchColors[c], panel.rect, rad);
                    const ThemeColor rim = isSel ? ThemeColor{255, 255, 255, 255}
                            : (isHov ? ThemeColor{215, 218, 224, 220} : ThemeColor{255, 255, 255, 45});
                    mb_.rectClipped(sr, rim, panel.rect, rad,
                            isSel ? std::max(1.8f, dip(2.0f, s)) : 1.0f);
                }
            }
            continue;
        }

        const bool isHovered = it.enabled &&
                (static_cast<int>(i) == panel.hoveredIndex || static_cast<int>(i) == panel.openSubmenuIndex);
        if (isHovered) {
            mb_.rectClipped(ir, itemHoverBg, panel.rect, dip(4.5f, s));
        }

        const float cy = (ir.y0 + ir.y1) * 0.5f;
        const ThemeColor fg = it.enabled ? theme.textPrimary : theme.textDisabled;
        const ThemeColor secFg = it.enabled ? theme.textSecondary : theme.textDisabled;
        const float markCx = ir.x0 + dip(15.0f, s);

        if (it.checked) {
            if (it.radio) {
                const float dotR = dip(2.6f, s);
                mb_.rectClipped(markCx - dotR, cy - dotR, markCx + dotR, cy + dotR,
                        theme.accent, panel.rect, dotR);
            } else {
                drawUiIcon(mb_, font_, UiIcon::Check, dip(11.5f, s), markCx, cy, theme.accent, s, &clip);
            }
        } else if (it.icon != UiIcon::None) {
            const ThemeColor iconCol = it.enabled ? theme.iconDefault : theme.textDisabled;
            drawUiIcon(mb_, font_, it.icon, dip(13.0f, s), markCx, cy, iconCol, s, &clip);
        }

        const float textX = ir.x0 + dip(panel.hasLeftColumn ? 30.0f : 11.0f, s);
        const UiFontSize fontSz = it.bold ? UiFontSize::RegularBold : UiFontSize::Regular;
        mb_.text(font_, it.label, fontSz, textX, ir.y0, ir.height(), true, fg, &clip);

        if (it.hasSubmenu()) {
            const float chevCx = ir.x1 - dip(13.0f, s);
            drawUiIcon(mb_, font_, UiIcon::ChevronRight, dip(9.5f, s), chevCx, cy, secFg, s, &clip);
        } else if (!it.shortcut.empty()) {
            const float sw = font_.measureText(it.shortcut, UiFontSize::Small).width;
            mb_.text(font_, it.shortcut, UiFontSize::Small,
                    ir.x1 - dip(11.0f, s) - sw, ir.y0, ir.height(), true, secFg, &clip);
        }
    }

    if (!footerTag.empty() && panel.footerRect.valid()) {
        const float sepY = std::round(panel.footerRect.y0);
        mb_.rect(panel.rect.x0 + dip(1.0f, s), sepY, panel.rect.x1 - dip(1.0f, s), sepY + 1.0f, sepColor);
        const ThemeColor tagColor = theme.darkMode ? ThemeColor{148, 152, 162, 190} : ThemeColor{110, 114, 124, 200};
        const float tw = font_.measureText(footerTag, UiFontSize::Small).width;
        const float tx = panel.footerRect.x1 - dip(11.0f, s) - tw;
        mb_.text(font_, footerTag, UiFontSize::Small,
                std::max(panel.footerRect.x0 + dip(10.0f, s), tx),
                panel.footerRect.y0 + 1.0f,
                std::max(1.0f, panel.footerRect.height() - 1.0f),
                true, tagColor, &panel.rect);
    }

    mb_.rect(panel.rect, menuBorder, menuRad, 1.0f);
}

void UiMenu::open(UiMenuModel model, const float anchorX, const float anchorY) {
    model_ = std::move(model);
    anchorX_ = anchorX;
    anchorY_ = anchorY;
    panels_.clear();
    open_ = !model_.items.empty();
    layoutDirty_ = true;
}

void UiMenu::close() {
    open_ = false;
    model_ = {};
    panels_.clear();
    layoutDirty_ = true;
}

const std::vector<UiMenuItem>* UiMenu::itemsForLevel(const size_t level) const {
    if (!open_) return nullptr;
    if (level == 0) return &model_.items;
    const std::vector<UiMenuItem>* cur = &model_.items;
    for (size_t i = 0; i < level; i++) {
        if (i >= panels_.size()) return nullptr;
        const int idx = panels_[i].openSubmenuIndex;
        if (idx < 0 || static_cast<size_t>(idx) >= cur->size()) return nullptr;
        const UiMenuItem& item = (*cur)[static_cast<size_t>(idx)];
        if (!item.hasSubmenu()) return nullptr;
        cur = &item.submenu;
    }
    return cur;
}

void UiMenu::layoutPanelAt(
        const size_t level,
        const std::vector<UiMenuItem>& items,
        const std::string& footerTag,
        const float preferredX,
        const float preferredY,
        const UiRect* parentItemRect,
        const int fbWidth,
        const int fbHeight,
        const float s,
        UiFontAtlas& font) {
    const float padOuter = dip(5.0f, s);
    const float itemH = std::max(dip(29.0f, s), font.textHeight(UiFontSize::Regular) + dip(14.0f, s));
    const float sepH = dip(9.0f, s);
    const float colorRowH = dip(52.0f, s);
    const float footerH = footerTag.empty()
            ? 0.0f
            : std::max(dip(22.0f, s), font.textHeight(UiFontSize::Small) + dip(10.0f, s));
    const bool hasLeftColumn = std::any_of(items.begin(), items.end(), [](const UiMenuItem& it) {
        return !it.isSeparator && !it.isColorSwatchRow &&
               (it.checked || it.radio || it.icon != UiIcon::None);
    });
    const float leftPad = dip(hasLeftColumn ? 30.0f : 11.0f, s);
    const float rightPad = dip(12.0f, s);
    const float shortcutGap = dip(20.0f, s);
    const float submenuRightW = dip(26.0f, s);

    float menuW = (level == 0 && model_.minWidthDip > 0.0f) ? dip(model_.minWidthDip, s) : 0.0f;
    float totalH = padOuter * 2.0f + footerH;
    for (const UiMenuItem& it : items) {
        if (it.isSeparator) {
            totalH += sepH;
            continue;
        }
        if (it.isColorSwatchRow) {
            totalH += colorRowH;
            continue;
        }
        totalH += itemH;
        const UiFontSize fsz = it.bold ? UiFontSize::RegularBold : UiFontSize::Regular;
        const float lw = font.measureText(it.label, fsz).width;
        float rw = rightPad;
        if (it.hasSubmenu()) {
            rw = submenuRightW;
        } else if (!it.shortcut.empty()) {
            rw = shortcutGap + font.measureText(it.shortcut, UiFontSize::Small).width + rightPad;
        }
        menuW = std::max(menuW, padOuter * 2.0f + leftPad + lw + rw);
    }
    if (!footerTag.empty()) {
        menuW = std::max(menuW, font.measureText(footerTag, UiFontSize::Small).width + dip(22.0f, s));
    }

    const float margin = dip(6.0f, s);
    const float maxW = std::max(dip(72.0f, s), static_cast<float>(fbWidth) - margin * 2.0f);
    menuW = std::ceil(std::clamp(menuW, std::min(dip(72.0f, s), maxW), maxW));

    float x = preferredX;
    float y = preferredY;

    if (parentItemRect != nullptr && level > 0 && (level - 1) < panels_.size()) {
        const UiRect& parentPanel = panels_[level - 1].rect;
        const float overlap = dip(4.0f, s);
        const float rightX = parentPanel.x1 - overlap;
        const float leftX = parentPanel.x0 - menuW + overlap;
        if (rightX + menuW <= static_cast<float>(fbWidth) - margin) {
            x = rightX;
        } else if (leftX >= margin) {
            x = leftX;
        } else {
            x = std::clamp(rightX, margin, std::max(margin, static_cast<float>(fbWidth) - menuW - margin));
        }
        y = parentItemRect->y0 - padOuter;
    } else {
        if (x + menuW > static_cast<float>(fbWidth) - margin) {
            x = model_.flipUpwardOnOverflow
                    ? std::max(margin, x - menuW)
                    : std::max(margin, static_cast<float>(fbWidth) - margin - menuW);
        }
        if (y + totalH > static_cast<float>(fbHeight) - margin) {
            if (model_.flipUpwardOnOverflow) {
                const float flippedY = y - totalH;
                y = (flippedY >= margin)
                        ? flippedY
                        : std::max(margin, static_cast<float>(fbHeight) - totalH - margin);
            } else {
                totalH = std::max(dip(48.0f, s), static_cast<float>(fbHeight) - margin - y);
            }
        }
    }

    x = std::round(std::clamp(x, margin, std::max(margin, static_cast<float>(fbWidth) - menuW - margin)));
    y = std::round(std::clamp(y, margin, std::max(margin, static_cast<float>(fbHeight) - totalH - margin)));

    if (panels_.size() <= level) {
        panels_.resize(level + 1);
    }
    UiMenuPanelLayout& panel = panels_[level];
    panel.rect = {x, y, x + menuW, y + totalH};
    panel.hasLeftColumn = hasLeftColumn;
    panel.itemRects.resize(items.size());
    panel.colorSwatchRects.clear();

    float curY = y + padOuter;
    for (size_t i = 0; i < items.size(); i++) {
        const UiMenuItem& it = items[i];
        const float h = it.isSeparator ? sepH : (it.isColorSwatchRow ? colorRowH : itemH);
        const UiRect ir{x + padOuter, curY, x + menuW - padOuter, curY + h};
        panel.itemRects[i] = ir;
        if (it.isColorSwatchRow && it.colorSwatchCount > 1) {
            const float swSz = dip(18.0f, s);
            const float innerX0 = ir.x0 + dip(10.0f, s);
            const float innerW = std::max(swSz * static_cast<float>(it.colorSwatchCount),
                    ir.width() - dip(20.0f, s));
            const float step = (innerW - swSz) / static_cast<float>(it.colorSwatchCount - 1);
            const float sy0 = ir.y0 + dip(24.0f, s);
            panel.colorSwatchRects.resize(static_cast<size_t>(it.colorSwatchCount));
            for (int c = 0; c < it.colorSwatchCount; c++) {
                const float sx = std::round(innerX0 + static_cast<float>(c) * step);
                panel.colorSwatchRects[static_cast<size_t>(c)] = {sx, sy0, sx + swSz, sy0 + swSz};
            }
        }
        curY += h;
    }
    if (!footerTag.empty()) {
        panel.footerRect = {x, curY, x + menuW, y + totalH};
    } else {
        panel.footerRect = {};
    }
}

void UiMenu::layout(const int fbWidth, const int fbHeight, const float dpiScale, UiFontAtlas& font) {
    if (!open_ || model_.items.empty()) {
        panels_.clear();
        return;
    }
    if (!layoutDirty_ &&
        lastLayoutW_ == fbWidth &&
        lastLayoutH_ == fbHeight &&
        std::abs(lastLayoutDpi_ - dpiScale) < 0.001f &&
        !panels_.empty()) {
        return;
    }

    lastLayoutW_ = fbWidth;
    lastLayoutH_ = fbHeight;
    lastLayoutDpi_ = dpiScale;
    layoutDirty_ = false;

    if (panels_.empty()) {
        panels_.resize(1);
    }
    layoutPanelAt(0, model_.items, model_.footerTag, anchorX_, anchorY_, nullptr, fbWidth, fbHeight, dpiScale, font);

    size_t depth = 1;
    while (depth <= panels_.size()) {
        const size_t parentLvl = depth - 1;
        const int subIdx = panels_[parentLvl].openSubmenuIndex;
        const auto* parentItems = itemsForLevel(parentLvl);
        if (parentItems == nullptr || subIdx < 0 || static_cast<size_t>(subIdx) >= parentItems->size()) {
            panels_.resize(depth);
            break;
        }
        const UiMenuItem& subOwner = (*parentItems)[static_cast<size_t>(subIdx)];
        if (!subOwner.hasSubmenu()) {
            panels_[parentLvl].openSubmenuIndex = -1;
            panels_.resize(depth);
            break;
        }
        const UiRect& ownerRect = panels_[parentLvl].itemRects[static_cast<size_t>(subIdx)];
        layoutPanelAt(depth, subOwner.submenu, {}, ownerRect.x1, ownerRect.y0, &ownerRect,
                fbWidth, fbHeight, dpiScale, font);
        depth++;
    }
}

void UiMenu::render(IUiMenuRenderer& renderer, const Theme& theme, const float dpiScale) const {
    if (!open_) return;
    for (size_t lvl = 0; lvl < panels_.size(); lvl++) {
        const auto* items = itemsForLevel(lvl);
        if (items == nullptr) break;
        const std::string& tag = (lvl == 0) ? model_.footerTag : std::string{};
        renderer.drawPanel(panels_[lvl], *items, tag, theme, dpiScale);
    }
}

void UiMenu::renderVulkan(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const int fbWidth,
        const int fbHeight,
        const float dpiScale) {
    if (!open_) return;
    layout(fbWidth, fbHeight, dpiScale, font);
    VulkanUiMenuRenderer renderer(mb, font);
    render(renderer, theme, dpiScale);
}

bool UiMenu::hitTestAnyPanel(const float x, const float y) const {
    if (!open_) return false;
    for (const UiMenuPanelLayout& p : panels_) {
        if (p.rect.contains(x, y)) return true;
    }
    return false;
}

bool UiMenu::hasInteractiveHover() const {
    if (!open_) return false;
    for (const UiMenuPanelLayout& p : panels_) {
        if (p.hoveredIndex >= 0 || p.hoveredColorSwatch >= 0) return true;
    }
    return false;
}

bool UiMenu::onMouseMove(
        const float x,
        const float y,
        const int fbWidth,
        const int fbHeight,
        const float dpiScale,
        UiFontAtlas& font) {
    if (!open_) return false;
    layout(fbWidth, fbHeight, dpiScale, font);

    // Hit-test topmost panel first so overlapping submenus win cleanly.
    int hitLevel = -1;
    int hitItem = -1;
    int hitSwatch = -1;
    for (int lvl = static_cast<int>(panels_.size()) - 1; lvl >= 0; lvl--) {
        const UiMenuPanelLayout& p = panels_[static_cast<size_t>(lvl)];
        if (!p.rect.contains(x, y)) continue;
        hitLevel = lvl;
        for (size_t c = 0; c < p.colorSwatchRects.size(); c++) {
            if (p.colorSwatchRects[c].valid() && p.colorSwatchRects[c].contains(x, y)) {
                hitSwatch = static_cast<int>(c);
                break;
            }
        }
        if (hitSwatch < 0) {
            for (size_t i = 0; i < p.itemRects.size(); i++) {
                if (p.itemRects[i].contains(x, y)) {
                    hitItem = static_cast<int>(i);
                    break;
                }
            }
        }
        break;
    }

    if (hitLevel < 0) {
        bool changed = false;
        if (!panels_.empty()) {
            if (panels_.back().hoveredIndex != -1) {
                panels_.back().hoveredIndex = -1;
                changed = true;
            }
            if (panels_.back().hoveredColorSwatch != -1) {
                panels_.back().hoveredColorSwatch = -1;
                changed = true;
            }
        }
        return changed;
    }

    const size_t lvl = static_cast<size_t>(hitLevel);
    const auto* items = itemsForLevel(lvl);
    if (items == nullptr) return false;

    int nextHover = -1;
    if (hitSwatch < 0 && hitItem >= 0 && static_cast<size_t>(hitItem) < items->size()) {
        const UiMenuItem& it = (*items)[static_cast<size_t>(hitItem)];
        if (!it.isSeparator && !it.isColorSwatchRow && it.enabled) {
            nextHover = hitItem;
        }
    }

    bool changed = false;
    if (panels_[lvl].hoveredIndex != nextHover) {
        panels_[lvl].hoveredIndex = nextHover;
        changed = true;
    }
    if (panels_[lvl].hoveredColorSwatch != hitSwatch) {
        panels_[lvl].hoveredColorSwatch = hitSwatch;
        changed = true;
    }
    // Clear deeper panel hovers when moving back to a parent panel.
    for (size_t deeper = lvl + 1; deeper < panels_.size(); deeper++) {
        if (panels_[deeper].hoveredIndex != -1) {
            panels_[deeper].hoveredIndex = -1;
            changed = true;
        }
        if (panels_[deeper].hoveredColorSwatch != -1) {
            panels_[deeper].hoveredColorSwatch = -1;
            changed = true;
        }
    }

    int desiredSub = -1;
    if (nextHover >= 0 && (*items)[static_cast<size_t>(nextHover)].hasSubmenu()) {
        desiredSub = nextHover;
    }
    if (panels_[lvl].openSubmenuIndex != desiredSub) {
        panels_[lvl].openSubmenuIndex = desiredSub;
        panels_.resize(lvl + 1);
        layoutDirty_ = true;
        layout(fbWidth, fbHeight, dpiScale, font);
        changed = true;
    }
    return changed;
}

UiMenu::ClickResult UiMenu::onMouseButton(
        const float x,
        const float y,
        const bool isLeft,
        const bool isPress,
        const int fbWidth,
        const int fbHeight,
        const float dpiScale,
        UiFontAtlas& font) {
    ClickResult res;
    if (!open_) return res;
    layout(fbWidth, fbHeight, dpiScale, font);

    int hitLevel = -1;
    int hitItem = -1;
    int hitSwatch = -1;
    for (int lvl = static_cast<int>(panels_.size()) - 1; lvl >= 0; lvl--) {
        const UiMenuPanelLayout& p = panels_[static_cast<size_t>(lvl)];
        if (!p.rect.contains(x, y)) continue;
        hitLevel = lvl;
        for (size_t c = 0; c < p.colorSwatchRects.size(); c++) {
            if (p.colorSwatchRects[c].valid() && p.colorSwatchRects[c].contains(x, y)) {
                hitSwatch = static_cast<int>(c);
                break;
            }
        }
        if (hitSwatch < 0) {
            for (size_t i = 0; i < p.itemRects.size(); i++) {
                if (p.itemRects[i].contains(x, y)) {
                    hitItem = static_cast<int>(i);
                    break;
                }
            }
        }
        break;
    }

    if (hitLevel < 0) {
        if (isPress) {
            close();
            res.closed = true;
            res.consumed = true;
        }
        return res;
    }

    res.consumed = true;
    if (!isLeft || isPress) {
        // Trigger on mouse-up (left click) so dragging into the menu feels natural.
        if (isLeft && isPress) {
            onMouseMove(x, y, fbWidth, fbHeight, dpiScale, font);
        }
        return res;
    }

    if (hitSwatch >= 0) {
        res.selectedColorSwatch = hitSwatch;
        close();
        res.closed = true;
        return res;
    }

    const size_t lvl = static_cast<size_t>(hitLevel);
    const auto* items = itemsForLevel(lvl);
    if (items == nullptr || hitItem < 0 || static_cast<size_t>(hitItem) >= items->size()) {
        return res;
    }
    const UiMenuItem& it = (*items)[static_cast<size_t>(hitItem)];
    if (it.isSeparator || it.isColorSwatchRow || !it.enabled) {
        return res;
    }
    if (it.hasSubmenu()) {
        if (panels_[lvl].openSubmenuIndex != hitItem) {
            panels_[lvl].openSubmenuIndex = hitItem;
            panels_.resize(lvl + 1);
            layoutDirty_ = true;
            layout(fbWidth, fbHeight, dpiScale, font);
        }
        return res;
    }

    res.invokedActionId = it.actionId;
    res.invokedCallback = it.onInvoke;
    close();
    res.closed = true;
    return res;
}

UiMenu::ClickResult UiMenu::onKey(
        const UiMenuKey key,
        const int fbWidth,
        const int fbHeight,
        const float dpiScale,
        UiFontAtlas& font) {
    ClickResult res;
    if (!open_) return res;
    layout(fbWidth, fbHeight, dpiScale, font);
    if (panels_.empty()) return res;

    res.consumed = true;
    if (key == UiMenuKey::Escape) {
        close();
        res.closed = true;
        return res;
    }

    const size_t activeLvl = panels_.size() - 1;
    const auto* items = itemsForLevel(activeLvl);
    if (items == nullptr || items->empty()) return res;

    auto stepIndex = [&](const int dir) {
        const int n = static_cast<int>(items->size());
        int cur = panels_[activeLvl].hoveredIndex;
        for (int attempt = 0; attempt < n; attempt++) {
            cur = (cur < 0) ? (dir > 0 ? 0 : n - 1) : ((cur + dir + n) % n);
            const UiMenuItem& it = (*items)[static_cast<size_t>(cur)];
            if (!it.isSeparator && !it.isColorSwatchRow && it.enabled) {
                panels_[activeLvl].hoveredIndex = cur;
                panels_[activeLvl].hoveredColorSwatch = -1;
                return;
            }
        }
    };

    if (key == UiMenuKey::Down) {
        stepIndex(1);
        return res;
    }
    if (key == UiMenuKey::Up) {
        stepIndex(-1);
        return res;
    }
    if (key == UiMenuKey::Left) {
        if (panels_.size() > 1) {
            panels_.pop_back();
            panels_.back().openSubmenuIndex = -1;
        }
        return res;
    }
    if (key == UiMenuKey::Right || key == UiMenuKey::Enter) {
        const int idx = panels_[activeLvl].hoveredIndex;
        if (idx < 0 || static_cast<size_t>(idx) >= items->size()) return res;
        const UiMenuItem& it = (*items)[static_cast<size_t>(idx)];
        if (it.isSeparator || it.isColorSwatchRow || !it.enabled) return res;
        if (it.hasSubmenu()) {
            panels_[activeLvl].openSubmenuIndex = idx;
            layoutDirty_ = true;
            layout(fbWidth, fbHeight, dpiScale, font);
            if (panels_.size() > activeLvl + 1) {
                const auto* childItems = itemsForLevel(activeLvl + 1);
                if (childItems != nullptr) {
                    for (size_t c = 0; c < childItems->size(); c++) {
                        if (!(*childItems)[c].isSeparator && !(*childItems)[c].isColorSwatchRow && (*childItems)[c].enabled) {
                            panels_.back().hoveredIndex = static_cast<int>(c);
                            break;
                        }
                    }
                }
            }
            return res;
        }
        if (key == UiMenuKey::Enter) {
            res.invokedActionId = it.actionId;
            res.invokedCallback = it.onInvoke;
            close();
            res.closed = true;
        }
        return res;
    }
    return res;
}
