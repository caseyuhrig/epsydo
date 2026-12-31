#include "explorer_ui.hpp"
#include "ui_text_input.hpp"

#include <algorithm>
#include <cmath>

namespace {

constexpr float RESIZE_EDGE_DIP = 8.0f;

// Crisp vector fallback icons drawn purely in Vulkan (used when system Fluent icon font is absent).
void drawPlus(UiMeshBuilder& mb, const float cx, const float cy, const float half,
              const float stroke, const ThemeColor c) {
    mb.rect(cx - half, cy - stroke * 0.5f, cx + half, cy + stroke * 0.5f, c);
    mb.rect(cx - stroke * 0.5f, cy - half, cx + stroke * 0.5f, cy + half, c);
}

void drawArrowLeft(UiMeshBuilder& mb, const float cx, const float cy, const float r,
                   const float stroke, const ThemeColor c) {
    mb.line(cx - r, cy, cx + r, cy, stroke, c);
    mb.line(cx - r, cy, cx - r * 0.1f, cy - r * 0.85f, stroke, c);
    mb.line(cx - r, cy, cx - r * 0.1f, cy + r * 0.85f, stroke, c);
}

void drawArrowRight(UiMeshBuilder& mb, const float cx, const float cy, const float r,
                    const float stroke, const ThemeColor c) {
    mb.line(cx - r, cy, cx + r, cy, stroke, c);
    mb.line(cx + r, cy, cx + r * 0.1f, cy - r * 0.85f, stroke, c);
    mb.line(cx + r, cy, cx + r * 0.1f, cy + r * 0.85f, stroke, c);
}

void drawArrowUp(UiMeshBuilder& mb, const float cx, const float cy, const float r,
                 const float stroke, const ThemeColor c) {
    mb.line(cx, cy - r, cx, cy + r, stroke, c);
    mb.line(cx, cy - r, cx - r * 0.85f, cy - r * 0.1f, stroke, c);
    mb.line(cx, cy - r, cx + r * 0.85f, cy - r * 0.1f, stroke, c);
}

void drawRefresh(UiMeshBuilder& mb, const float cx, const float cy, const float r,
                 const float stroke, const ThemeColor c) {
    // Open 280-degree arc (leaves clean gap before arrowhead so arrow never intersects the tail).
    constexpr int SEGMENTS = 16;
    constexpr float startAng = -0.35f;  // top-right tip
    constexpr float endAng = -5.25f;    // counterclockwise ~280 deg
    for (int i = 0; i < SEGMENTS; i++) {
        const float t0 = startAng + (endAng - startAng) * (static_cast<float>(i) / SEGMENTS);
        const float t1 = startAng + (endAng - startAng) * (static_cast<float>(i + 1) / SEGMENTS);
        mb.line(cx + std::cos(t0) * r, cy + std::sin(t0) * r,
                cx + std::cos(t1) * r, cy + std::sin(t1) * r, stroke, c);
    }
    const float tipX = cx + std::cos(startAng) * r;
    const float tipY = cy + std::sin(startAng) * r;
    mb.line(tipX, tipY, tipX - r * 0.45f, tipY - r * 0.15f, stroke, c);
    mb.line(tipX, tipY, tipX - r * 0.05f, tipY - r * 0.50f, stroke, c);
}

void drawChevronRight(UiMeshBuilder& mb, const float cx, const float cy, const float r,
                      const float stroke, const ThemeColor c) {
    mb.line(cx - r * 0.45f, cy - r * 0.85f, cx + r * 0.45f, cy, stroke, c);
    mb.line(cx + r * 0.45f, cy, cx - r * 0.45f, cy + r * 0.85f, stroke, c);
}

void drawMagnifier(UiMeshBuilder& mb, const float cx, const float cy, const float r,
                   const float stroke, const ThemeColor c) {
    const float cr = r * 0.68f;
    const float ccx = cx - r * 0.15f;
    const float ccy = cy - r * 0.15f;
    mb.rect(ccx - cr, ccy - cr, ccx + cr, ccy + cr, c, cr, stroke);
    mb.line(ccx + cr * 0.68f, ccy + cr * 0.68f, cx + r * 0.92f, cy + r * 0.92f, stroke * 1.15f, c);
}

void drawPin(UiMeshBuilder& mb, const float cx, const float cy, const float r,
             const float stroke, const ThemeColor c) {
    // Minimal Win11 Quick Access pushpin silhouette tilted 45 degrees.
    mb.line(cx - r * 0.1f, cy - r * 0.75f, cx + r * 0.75f, cy + r * 0.1f, stroke * 1.1f, c);
    mb.line(cx + r * 0.35f, cy - r * 0.35f, cx - r * 0.25f, cy + r * 0.25f, stroke * 1.6f, c);
    mb.line(cx - r * 0.25f, cy + r * 0.25f, cx - r * 0.80f, cy + r * 0.80f, stroke, c);
}

ExplorerActionId mapScrollbarHit(
        const UiScrollbarPart part,
        const ExplorerActionId upAction,
        const ExplorerActionId downAction,
        const ExplorerActionId trackAction) {
    switch (part) {
        case UiScrollbarPart::Up: return upAction;
        case UiScrollbarPart::Down: return downAction;
        case UiScrollbarPart::Track: return trackAction;
        case UiScrollbarPart::None: return ExplorerActionId::None;
    }
    return ExplorerActionId::None;
}

UiScrollbarPart hoveredScrollbarPart(
        const ExplorerActionId hoveredAction,
        const ExplorerActionId upAction,
        const ExplorerActionId downAction,
        const ExplorerActionId trackAction) {
    if (hoveredAction == upAction) return UiScrollbarPart::Up;
    if (hoveredAction == downAction) return UiScrollbarPart::Down;
    if (hoveredAction == trackAction) return UiScrollbarPart::Track;
    return UiScrollbarPart::None;
}

}  // namespace

ExplorerRegions computeExplorerRegions(
        const int fbWidth, const int fbHeight, const float dpiScale,
        const ExplorerTheme& theme,
        const ExplorerUiState& state,
        UiFontAtlas& font) {
    ExplorerRegions r;
    r.fbWidth = fbWidth;
    r.fbHeight = fbHeight;
    r.dpiScale = std::clamp(dpiScale, 1.0f, 3.0f);
    r.borderPx = state.maximized ? 0 : std::max(1, static_cast<int>(std::lround(theme.borderThicknessDip * r.dpiScale)));

    const float b = static_cast<float>(r.borderPx);
    const float fw = static_cast<float>(fbWidth);
    const float fh = static_cast<float>(fbHeight);

    if (!state.chromeVisible) {
        r.gridRect = {b, b, std::max(b, fw - b), std::max(b, fh - b)};
        updateExplorerGridScrollbar(r, state);
        return r;
    }

    const float titleH = dip(38.0f, r.dpiScale);
    const float addrH = dip(44.0f, r.dpiScale);
    const float cmdH = dip(40.0f, r.dpiScale);
    const float statusH = dip(26.0f, r.dpiScale);

    r.titleBar = {b, b, fw - b, b + titleH};
    r.addressBar = {b, r.titleBar.y1, fw - b, r.titleBar.y1 + addrH};
    r.commandBar = {b, r.addressBar.y1 + 1.0f, fw - b, r.addressBar.y1 + 1.0f + cmdH};
    r.statusBar = {b, std::max(r.commandBar.y1 + 1.0f, fh - b - statusH), fw - b, fh - b};

    const float bodyTop = r.commandBar.y1 + 1.0f;
    const float bodyBottom = std::max(bodyTop, r.statusBar.y0);

    const float maxNavW = std::max(dip(140.0f, r.dpiScale), fw * 0.45f);
    const float navW = std::clamp(dip(static_cast<float>(state.navPaneWidthDip), r.dpiScale),
            dip(140.0f, r.dpiScale), maxNavW);
    const bool showNav = (fw >= dip(420.0f, r.dpiScale));
    if (showNav) {
        r.navPane = {b, bodyTop, b + navW, bodyBottom};
        const float splitHalf = dip(3.0f, r.dpiScale);
        r.navSplitter = {r.navPane.x1 - splitHalf, bodyTop, r.navPane.x1 + splitHalf, bodyBottom};
        r.gridRect = {r.navPane.x1 + 1.0f, bodyTop, fw - b, bodyBottom};
    } else {
        r.gridRect = {b, bodyTop, fw - b, bodyBottom};
    }

    // Window caption buttons (Min, Max, Close) at top-right of titleBar.
    const float capW = dip(46.0f, r.dpiScale);
    const float capH = dip(32.0f, r.dpiScale);
    r.btnClose = {r.titleBar.x1 - capW, r.titleBar.y0, r.titleBar.x1, r.titleBar.y0 + capH};
    r.btnMaximize = {r.btnClose.x0 - capW, r.titleBar.y0, r.btnClose.x0, r.titleBar.y0 + capH};
    r.btnMinimize = {r.btnMaximize.x0 - capW, r.titleBar.y0, r.btnMaximize.x0, r.titleBar.y0 + capH};

    // Tabs along top-left of titleBar (strictly constrained left of Min/Max/Close caption buttons).
    const float tabStartX = r.titleBar.x0 + dip(8.0f, r.dpiScale);
    const float tabTop = r.titleBar.y0 + dip(6.0f, r.dpiScale);
    const float tabBottom = r.titleBar.y1;
    const float newTabSize = dip(28.0f, r.dpiScale);
    const float plusGap = dip(4.0f, r.dpiScale);
    const float tabGap = dip(2.0f, r.dpiScale);
    const float minTabW = dip(36.0f, r.dpiScale);
    const float hardTabsRight = std::max(tabStartX, r.btnMinimize.x0 - newTabSize - plusGap - dip(8.0f, r.dpiScale));
    const float desiredTabsRight = r.btnMinimize.x0 - newTabSize - dip(48.0f, r.dpiScale);
    const float tabsRightLimit = (desiredTabsRight >= tabStartX + dip(72.0f, r.dpiScale))
            ? std::min(desiredTabsRight, hardTabsRight)
            : hardTabsRight;
    const size_t tabCount = std::max<size_t>(1, state.tabs.size());
    const float availForTabs = std::max(0.0f, tabsRightLimit - tabStartX);
    const float rawTabW = (availForTabs - tabGap * static_cast<float>(tabCount - 1)) / static_cast<float>(tabCount);
    const float tabW = std::clamp(rawTabW, minTabW, dip(210.0f, r.dpiScale));

    float tx = tabStartX;
    r.tabRects.reserve(state.tabs.size());
    r.tabCloseRects.reserve(state.tabs.size());
    const float closeSz = dip(20.0f, r.dpiScale);
    const float closePad = dip(6.0f, r.dpiScale);
    for (size_t i = 0; i < state.tabs.size(); i++) {
        if (tx + minTabW > tabsRightLimit + 0.5f) break;
        const float x1 = std::min(tx + tabW, tabsRightLimit);
        if (x1 <= tx) break;
        UiRect tr{tx, tabTop, x1, tabBottom};
        r.tabRects.push_back(tr);
        const float cy = (tr.y0 + tr.y1) * 0.5f;
        if (tr.width() >= closeSz + closePad * 2.0f) {
            r.tabCloseRects.push_back({
                tr.x1 - closeSz - closePad, cy - closeSz * 0.5f,
                tr.x1 - closePad, cy + closeSz * 0.5f
            });
        } else {
            r.tabCloseRects.push_back({});
        }
        tx = tr.x1 + tabGap;
    }
    const float plusCy = (tabTop + tabBottom) * 0.5f;
    const float plusX0 = std::min(tx + plusGap, tabsRightLimit + plusGap);
    if (plusX0 + newTabSize <= r.btnMinimize.x0 - dip(4.0f, r.dpiScale)) {
        r.newTabRect = {
            plusX0, plusCy - newTabSize * 0.5f,
            plusX0 + newTabSize, plusCy + newTabSize * 0.5f
        };
    } else {
        r.newTabRect = {};
    }

    // Address bar: Back, Forward, Up, Refresh + Breadcrumb Pill + Placeholder Search Pill.
    const float navBtnSz = dip(34.0f, r.dpiScale);
    const float navBtnGap = dip(2.0f, r.dpiScale);
    const float addrCy = (r.addressBar.y0 + r.addressBar.y1) * 0.5f;
    float ax = r.addressBar.x0 + dip(8.0f, r.dpiScale);
    auto nextNavBtn = [&]() -> UiRect {
        UiRect br{ax, addrCy - navBtnSz * 0.5f, ax + navBtnSz, addrCy + navBtnSz * 0.5f};
        ax = br.x1 + navBtnGap;
        return br;
    };
    r.btnBack = nextNavBtn();
    r.btnForward = nextNavBtn();
    r.btnUp = nextNavBtn();
    r.btnRefresh = nextNavBtn();

    const float pillH = dip(30.0f, r.dpiScale);
    const float pillPad = dip(10.0f, r.dpiScale);
    const bool showSearch = (r.addressBar.width() >= dip(580.0f, r.dpiScale));
    const float searchW = showSearch
            ? std::clamp(r.addressBar.width() * 0.22f, dip(170.0f, r.dpiScale), dip(260.0f, r.dpiScale))
            : 0.0f;
    if (showSearch) {
        r.searchPill = {
            r.addressBar.x1 - pillPad - searchW, addrCy - pillH * 0.5f,
            r.addressBar.x1 - pillPad, addrCy + pillH * 0.5f
        };
        if (!state.searchQuery.empty()) {
            const float clrSz = dip(22.0f, r.dpiScale);
            r.searchClearRect = {
                r.searchPill.x1 - dip(5.0f, r.dpiScale) - clrSz,
                addrCy - clrSz * 0.5f,
                r.searchPill.x1 - dip(5.0f, r.dpiScale),
                addrCy + clrSz * 0.5f
            };
        }
    }
    const float addrPillRight = showSearch ? (r.searchPill.x0 - dip(8.0f, r.dpiScale)) : (r.addressBar.x1 - pillPad);
    r.addressPill = {
        ax + dip(6.0f, r.dpiScale), addrCy - pillH * 0.5f,
        std::max(ax + dip(60.0f, r.dpiScale), addrPillRight), addrCy + pillH * 0.5f
    };

    // Breadcrumb clickable rects inside addressPill (right-aligned overflow if path is very long).
    r.breadcrumbRects.resize(state.breadcrumbs.size());
    if (!state.breadcrumbs.empty() && r.addressPill.valid()) {
        const float s = r.dpiScale;
        const float segPadX = dip(7.0f, s);
        const float chevW = dip(14.0f, s);
        const float ellipsisW = dip(24.0f, s);
        const float leftPad = dip(10.0f, s);
        const float rightPad = dip(6.0f, s);
        const float pillRightLimit = r.addressPill.x1 - rightPad;
        const float maxW = std::max(0.0f, pillRightLimit - (r.addressPill.x0 + leftPad));
        std::vector<float> segWidths(state.breadcrumbs.size(), 0.0f);
        float totalAllW = 0.0f;
        for (size_t i = 0; i < state.breadcrumbs.size(); i++) {
            segWidths[i] = font.measureText(state.breadcrumbs[i].label, UiFontSize::Regular).width + segPadX * 2.0f;
            totalAllW += segWidths[i] + (i > 0 ? chevW : 0.0f);
        }
        size_t firstVisible = 0;
        if (totalAllW > maxW) {
            // Reserve width for the leading "..." indicator up front so visible segments fit cleanly.
            const float fitBudget = std::max(0.0f, maxW - ellipsisW);
            firstVisible = state.breadcrumbs.size();
            float usedW = 0.0f;
            for (size_t i = state.breadcrumbs.size(); i > 0; i--) {
                const float needed = segWidths[i - 1] + (firstVisible < state.breadcrumbs.size() ? chevW : 0.0f);
                if (usedW + needed > fitBudget && firstVisible < state.breadcrumbs.size()) {
                    break;
                }
                usedW += needed;
                firstVisible = i - 1;
            }
        }
        float bx = r.addressPill.x0 + leftPad;
        if (firstVisible > 0) {
            bx += ellipsisW;  // space for leading "..."
        }
        for (size_t i = firstVisible; i < state.breadcrumbs.size(); i++) {
            const float avail = pillRightLimit - bx;
            if (avail <= dip(8.0f, s)) break;
            const float w = std::min(segWidths[i], avail);
            r.breadcrumbRects[i] = {bx, r.addressPill.y0 + dip(2.0f, s), bx + w, r.addressPill.y1 - dip(2.0f, s)};
            bx += w + chevW;
            if (bx >= pillRightLimit) break;
        }
    }

    // Command bar buttons (Win11 Explorer layout with grouped dividers & Sort/View/Tools dropdowns).
    const float cmdBtnH = dip(28.0f, r.dpiScale);
    const float cmdCy = (r.commandBar.y0 + r.commandBar.y1) * 0.5f;
    float cx = r.commandBar.x0 + dip(10.0f, r.dpiScale);
    const float cmdGap = dip(4.0f, r.dpiScale);
    const float iconPad = font.hasIconFont() ? dip(18.0f, r.dpiScale) : 0.0f;
    const float chevPad = dip(15.0f, r.dpiScale);
    auto addCmd = [&](const ExplorerActionId act, const std::string& label, const uint32_t fluentIcon,
                      const bool active, const bool enabled, const bool hasChevron = false) {
        const float textW = font.measureText(label, UiFontSize::Regular).width;
        const float w = dip(18.0f, r.dpiScale) + (fluentIcon != 0 ? iconPad : 0.0f) + textW + (hasChevron ? chevPad : 0.0f);
        if (cx + w > r.commandBar.x1 - dip(108.0f, r.dpiScale)) return;
        r.commandButtons.push_back({
            act, label, fluentIcon,
            {cx, cmdCy - cmdBtnH * 0.5f, cx + w, cmdCy + cmdBtnH * 0.5f},
            active, enabled, hasChevron
        });
        cx += w + cmdGap;
    };
    auto addSep = [&]() {
        if (cx + dip(12.0f, r.dpiScale) > r.commandBar.x1 - dip(112.0f, r.dpiScale)) return;
        cx += dip(3.0f, r.dpiScale);
        r.commandSeparatorsX.push_back(std::round(cx));
        cx += dip(7.0f, r.dpiScale);
    };

    addCmd(ExplorerActionId::CmdNewFolder, "New", 0xE710, false, true, false);
    addSep();
    addCmd(ExplorerActionId::CmdRename, "Rename", 0xE8AC, false, state.selectedCount == 1, false);
    addCmd(ExplorerActionId::CmdDelete, "Delete", 0xE74D, false, state.selectedCount > 0, false);
    addSep();
    addCmd(ExplorerActionId::CmdSortMenu, "Sort", 0xE8CB,
            state.openDropdown == ExplorerDropdownKind::Sort, true, true);
    addCmd(ExplorerActionId::CmdViewMenu, "View", state.galleryMode ? 0xF0E2 : 0xE80A,
            state.openDropdown == ExplorerDropdownKind::View, true, true);
    addCmd(ExplorerActionId::CmdFilterMenu, "Filter", 0xE71C,
            state.openDropdown == ExplorerDropdownKind::Filter ||
            state.filterType != ExplorerFilterType::All ||
            state.filterOrient != ExplorerOrientationFilter::Any ||
            state.filterColor != 0,
            true, true);
    addCmd(ExplorerActionId::CmdToolsMenu, "Tools", 0xE90F,
            state.openDropdown == ExplorerDropdownKind::Tools || state.similarReviewActive, true, true);

    // Right-aligned "Minimal (N)" toggle button.
    const std::string minLabel = "Minimal (N)";
    const float minW = font.measureText(minLabel, UiFontSize::Regular).width + dip(18.0f, r.dpiScale);
    if (r.commandBar.x1 - dip(10.0f, r.dpiScale) - minW > cx) {
        r.commandButtons.push_back({
            ExplorerActionId::CmdToggleChrome,
            minLabel,
            0,
            {r.commandBar.x1 - dip(10.0f, r.dpiScale) - minW, cmdCy - cmdBtnH * 0.5f,
             r.commandBar.x1 - dip(10.0f, r.dpiScale), cmdCy + cmdBtnH * 0.5f},
            false, true, false
        });
    }

    // Active Win11 toolbar dropdown menu layout (anchored beneath Sort / View / Filter / Tools).
    if (state.openDropdown != ExplorerDropdownKind::None) {
        ExplorerActionId anchorAct = ExplorerActionId::None;
        if (state.openDropdown == ExplorerDropdownKind::Sort) anchorAct = ExplorerActionId::CmdSortMenu;
        else if (state.openDropdown == ExplorerDropdownKind::View) anchorAct = ExplorerActionId::CmdViewMenu;
        else if (state.openDropdown == ExplorerDropdownKind::Filter) anchorAct = ExplorerActionId::CmdFilterMenu;
        else if (state.openDropdown == ExplorerDropdownKind::Tools) anchorAct = ExplorerActionId::CmdToolsMenu;

        UiRect anchorRect{};
        for (const auto& b : r.commandButtons) {
            if (b.action == anchorAct) {
                anchorRect = b.rect;
                break;
            }
        }
        if (anchorRect.valid()) {
            auto pushItem = [&](const ExplorerMenuAction act, const std::string& label,
                                const std::string& shortcut, const bool checked,
                                const bool radio, const bool enabled = true) {
                r.dropdownItems.push_back({act, label, shortcut, {}, false, false, checked, radio, enabled});
            };
            auto pushSep = [&]() {
                r.dropdownItems.push_back({ExplorerMenuAction::None, {}, {}, {}, true, false, false, false, false});
            };
            auto pushColorRow = [&]() {
                r.dropdownItems.push_back({ExplorerMenuAction::None, "Dominant color", {}, {}, false, true, false, false, true});
            };

            if (state.openDropdown == ExplorerDropdownKind::Sort) {
                pushItem(ExplorerMenuAction::SortLastModified, "Last modified", "S", state.sortOrder == 0, true);
                pushItem(ExplorerMenuAction::SortName, "Name", "", state.sortOrder == 1, true);
                pushSep();
                pushItem(ExplorerMenuAction::SortAscending, "Ascending", "", state.sortAscending, true);
                pushItem(ExplorerMenuAction::SortDescending, "Descending", "", !state.sortAscending, true);
            } else if (state.openDropdown == ExplorerDropdownKind::View) {
                pushItem(ExplorerMenuAction::ViewGridUniform, "Uniform grid", "G", !state.galleryMode, true);
                pushItem(ExplorerMenuAction::ViewGalleryJustified, "Justified gallery", "G", state.galleryMode, true);
                pushSep();
                pushItem(ExplorerMenuAction::SizeExtraLarge, "Extra large icons", "", state.thumbCellSize >= 296, true);
                pushItem(ExplorerMenuAction::SizeLarge, "Large icons", "", state.thumbCellSize >= 236 && state.thumbCellSize < 296, true);
                pushItem(ExplorerMenuAction::SizeMedium, "Medium icons", "", state.thumbCellSize >= 180 && state.thumbCellSize < 236, true);
                pushItem(ExplorerMenuAction::SizeSmall, "Small icons", "", state.thumbCellSize >= 128 && state.thumbCellSize < 180, true);
                pushItem(ExplorerMenuAction::SizeCompact, "Compact icons", "", state.thumbCellSize < 128, true);
                pushSep();
                pushItem(ExplorerMenuAction::ToggleFilenames, "Filenames", "C", state.captionsVisible, false);
                pushItem(ExplorerMenuAction::ToggleOnlineMediaArt, "Online artwork", "", state.onlineMediaArt, false);
                pushItem(ExplorerMenuAction::ToggleMoviePosters, "Use movie posters", "", state.useMoviePosters, false);
                pushItem(ExplorerMenuAction::ToggleFavoritesOnly, "Favorites only", "F", state.favoritesOnly, false);
                pushItem(ExplorerMenuAction::ToggleMinimalMode, "Minimal mode", "N", !state.chromeVisible, false);
                pushSep();
                pushItem(ExplorerMenuAction::ConfigureTmdbApiKey,
                        state.hasTmdbApiKey ? "TMDB API key (set)..." : "Set TMDB API key...",
                        "", false, false);
            } else if (state.openDropdown == ExplorerDropdownKind::Filter) {
                pushItem(ExplorerMenuAction::FilterTypeAll, "All items", "", state.filterType == ExplorerFilterType::All, true);
                pushItem(ExplorerMenuAction::FilterTypeImages, "Images only", "", state.filterType == ExplorerFilterType::Images, true);
                pushItem(ExplorerMenuAction::FilterTypeVideos, "Videos only", "", state.filterType == ExplorerFilterType::Videos, true);
                pushItem(ExplorerMenuAction::FilterTypeAnimated, "Animated (GIF / WebP)", "", state.filterType == ExplorerFilterType::Animated, true);
                pushItem(ExplorerMenuAction::FilterTypeFolders, "Folders only", "", state.filterType == ExplorerFilterType::Folders, true);
                pushSep();
                pushItem(ExplorerMenuAction::FilterOrientAny, "Any orientation", "", state.filterOrient == ExplorerOrientationFilter::Any, true);
                pushItem(ExplorerMenuAction::FilterOrientLandscape, "Landscape", "", state.filterOrient == ExplorerOrientationFilter::Landscape, true);
                pushItem(ExplorerMenuAction::FilterOrientPortrait, "Portrait", "", state.filterOrient == ExplorerOrientationFilter::Portrait, true);
                pushItem(ExplorerMenuAction::FilterOrientSquare, "Square", "", state.filterOrient == ExplorerOrientationFilter::Square, true);
                pushSep();
                pushColorRow();
                pushSep();
                pushItem(ExplorerMenuAction::FilterClearAll, "Clear all filters", "Esc", false, false, state.hasActiveFilter());
            } else if (state.openDropdown == ExplorerDropdownKind::Tools) {
                pushItem(ExplorerMenuAction::ToolFindSimilar, "Find visually similar...", "", state.similarReviewActive, false, state.canDedupe);
                pushItem(ExplorerMenuAction::ToolExactDuplicates, "Find exact duplicates...", "", false, false, state.canDedupe);
                pushSep();
                pushItem(ExplorerMenuAction::ToolMoveFavorites, "Move favorites...", "M", false, false, state.hasFolderFavorites);
            }

            const float s = r.dpiScale;
            const float padOuter = dip(5.0f, s);
            const float itemH = dip(30.0f, s);
            const float sepH = dip(9.0f, s);
            const float colorRowH = dip(52.0f, s);
            const float leftMarkW = dip(26.0f, s);
            const float rightPad = dip(14.0f, s);
            const float shortcutGap = dip(24.0f, s);

            float menuW = dip(state.openDropdown == ExplorerDropdownKind::Filter ? 256.0f : 196.0f, s);
            float totalH = padOuter * 2.0f;
            for (const auto& it : r.dropdownItems) {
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
            r.dropdownRect = {std::round(mx0), std::round(my0), std::round(mx0 + menuW), std::round(my1)};

            float iy = r.dropdownRect.y0 + padOuter;
            for (auto& it : r.dropdownItems) {
                if (it.isSeparator) {
                    it.rect = {r.dropdownRect.x0 + dip(10.0f, s), iy, r.dropdownRect.x1 - dip(10.0f, s), iy + sepH};
                    iy += sepH;
                } else if (it.isColorRow) {
                    it.rect = {r.dropdownRect.x0 + padOuter, iy, r.dropdownRect.x1 - padOuter, iy + colorRowH};
                    // Layout 10 circular color swatches (Any + 9 color buckets) cleanly inside the row.
                    constexpr int kSwatches = 10;
                    const float swSz = dip(18.0f, s);
                    const float innerX0 = it.rect.x0 + dip(10.0f, s);
                    const float innerW = std::max(swSz * kSwatches, it.rect.width() - dip(20.0f, s));
                    const float step = (innerW - swSz) / static_cast<float>(kSwatches - 1);
                    const float sy0 = it.rect.y0 + dip(24.0f, s);
                    r.dropdownColorRects.resize(kSwatches);
                    for (int c = 0; c < kSwatches; c++) {
                        const float sx = std::round(innerX0 + static_cast<float>(c) * step);
                        r.dropdownColorRects[static_cast<size_t>(c)] = {sx, sy0, sx + swSz, sy0 + swSz};
                    }
                    iy += colorRowH;
                } else {
                    it.rect = {r.dropdownRect.x0 + padOuter, iy, r.dropdownRect.x1 - padOuter, iy + itemH};
                    iy += itemH;
                }
            }
        }
    }

    // Nav tree scroll metrics (slim Win11 scrollbar with top/bottom arrows, no track background).
    r.navRowHeight = dip(28.0f, r.dpiScale);
    if (r.navPane.valid()) {
        const float contentH = static_cast<float>(state.navRows.size()) * r.navRowHeight + dip(12.0f, r.dpiScale);
        r.navMaxScrollY = std::max(0.0f, contentH - r.navPane.height());
        r.navScrollbar.compute(r.navPane, r.dpiScale, state.navScrollY, r.navMaxScrollY, r.navPane.height());
        r.navScrollbarUp = r.navScrollbar.up;
        r.navScrollbarDown = r.navScrollbar.down;
        r.navScrollbarTrack = r.navScrollbar.track;
        r.navScrollbarThumb = r.navScrollbar.thumb;
    }

    // Main thumbnail grid scrollbar metrics (same slim Win11 style with top/bottom arrows).
    updateExplorerGridScrollbar(r, state);

    // Status bar thumb size quick buttons on right.
    const float sbBtnW = dip(22.0f, r.dpiScale);
    const float sbBtnH = dip(18.0f, r.dpiScale);
    const float sbCy = (r.statusBar.y0 + r.statusBar.y1) * 0.5f;
    r.statusThumbPlus = {
        r.statusBar.x1 - dip(10.0f, r.dpiScale) - sbBtnW, sbCy - sbBtnH * 0.5f,
        r.statusBar.x1 - dip(10.0f, r.dpiScale), sbCy + sbBtnH * 0.5f
    };
    r.statusThumbMinus = {
        r.statusThumbPlus.x0 - dip(4.0f, r.dpiScale) - sbBtnW, sbCy - sbBtnH * 0.5f,
        r.statusThumbPlus.x0 - dip(4.0f, r.dpiScale), sbCy + sbBtnH * 0.5f
    };

    return r;
}

void updateExplorerGridScrollbar(ExplorerRegions& r, const ExplorerUiState& state) {
    r.gridScrollbar.compute(r.gridRect, r.dpiScale, state.gridScrollY, state.gridMaxScrollY, state.gridViewportH);
    r.gridScrollbarUp = r.gridScrollbar.up;
    r.gridScrollbarDown = r.gridScrollbar.down;
    r.gridScrollbarTrack = r.gridScrollbar.track;
    r.gridScrollbarThumb = r.gridScrollbar.thumb;
}

ExplorerHitResult hitTestExplorerUi(
        const ExplorerRegions& r,
        const ExplorerUiState& state,
        const float px, const float py) {
    if (!state.chromeVisible) {
        if (const ExplorerActionId sbAct = mapScrollbarHit(
                    r.gridScrollbar.hitTest(px, py),
                    ExplorerActionId::GridScrollbarUp,
                    ExplorerActionId::GridScrollbarDown,
                    ExplorerActionId::GridScrollbar);
            sbAct != ExplorerActionId::None) {
            return {sbAct, -1, 0};
        }
        if (r.gridRect.contains(px, py)) {
            return {ExplorerActionId::GridArea, -1, 0};
        }
        return {};
    }

    // Active toolbar dropdown menu takes top hit-test priority.
    if (state.openDropdown != ExplorerDropdownKind::None && r.dropdownRect.valid()) {
        if (r.dropdownRect.contains(px, py)) {
            for (size_t c = 0; c < r.dropdownColorRects.size(); c++) {
                if (r.dropdownColorRects[c].valid() && r.dropdownColorRects[c].contains(px, py)) {
                    return {ExplorerActionId::DropdownColorSwatch, static_cast<int>(c), 0};
                }
            }
            for (size_t i = 0; i < r.dropdownItems.size(); i++) {
                const auto& it = r.dropdownItems[i];
                if (!it.isSeparator && !it.isColorRow && it.enabled && it.rect.contains(px, py)) {
                    return {ExplorerActionId::DropdownItem, static_cast<int>(i), 0};
                }
            }
            return {ExplorerActionId::DropdownBackdrop, -1, 0};
        }
        // Still allow hovering/clicking the Sort / View / Filter / Tools toolbar triggers to switch or toggle menus.
        for (size_t i = 0; i < r.commandButtons.size(); i++) {
            const auto& b = r.commandButtons[i];
            if ((b.action == ExplorerActionId::CmdSortMenu ||
                 b.action == ExplorerActionId::CmdViewMenu ||
                 b.action == ExplorerActionId::CmdFilterMenu ||
                 b.action == ExplorerActionId::CmdToolsMenu) &&
                b.rect.contains(px, py)) {
                return {b.action, static_cast<int>(i), 0};
            }
        }
        return {ExplorerActionId::DropdownDismiss, -1, 0};
    }

    // Caption buttons.
    if (r.btnClose.contains(px, py)) return {ExplorerActionId::CaptionClose, -1, 0};
    if (r.btnMaximize.contains(px, py)) return {ExplorerActionId::CaptionMaximize, -1, 0};
    if (r.btnMinimize.contains(px, py)) return {ExplorerActionId::CaptionMinimize, -1, 0};

    // Tabs & close buttons.
    for (size_t i = 0; i < r.tabRects.size(); i++) {
        if (i < r.tabCloseRects.size() && r.tabCloseRects[i].contains(px, py)) {
            return {ExplorerActionId::TabClose, static_cast<int>(i), 0};
        }
        if (r.tabRects[i].contains(px, py)) {
            return {ExplorerActionId::TabSelect, static_cast<int>(i), 0};
        }
    }
    if (r.newTabRect.contains(px, py)) return {ExplorerActionId::TabNew, -1, 0};
    if (r.titleBar.contains(px, py)) return {ExplorerActionId::CaptionDrag, -1, 0};

    // Address bar.
    if (r.btnBack.contains(px, py)) return {ExplorerActionId::NavBack, -1, 0};
    if (r.btnForward.contains(px, py)) return {ExplorerActionId::NavForward, -1, 0};
    if (r.btnUp.contains(px, py)) return {ExplorerActionId::NavUp, -1, 0};
    if (r.btnRefresh.contains(px, py)) return {ExplorerActionId::NavRefresh, -1, 0};
    for (size_t i = 0; i < r.breadcrumbRects.size(); i++) {
        if (r.breadcrumbRects[i].valid() && r.breadcrumbRects[i].contains(px, py)) {
            return {ExplorerActionId::BreadcrumbClick, static_cast<int>(i), 0};
        }
    }
    if (r.searchClearRect.valid() && r.searchClearRect.contains(px, py)) {
        return {ExplorerActionId::SearchClear, -1, 0};
    }
    if (r.searchPill.valid() && r.searchPill.contains(px, py)) {
        return {ExplorerActionId::SearchBoxClick, -1, 0};
    }

    // Command bar.
    for (size_t i = 0; i < r.commandButtons.size(); i++) {
        if (r.commandButtons[i].enabled && r.commandButtons[i].rect.contains(px, py)) {
            return {r.commandButtons[i].action, static_cast<int>(i), 0};
        }
    }

    // Splitter takes priority at navPane/grid boundary.
    if (r.navSplitter.valid() && r.navSplitter.contains(px, py)) {
        return {ExplorerActionId::NavSplitter, -1, 0};
    }

    // Left Navigation pane scrollbar (up/down arrows + track).
    if (const ExplorerActionId sbAct = mapScrollbarHit(
                r.navScrollbar.hitTest(px, py),
                ExplorerActionId::NavScrollbarUp,
                ExplorerActionId::NavScrollbarDown,
                ExplorerActionId::NavScrollbar);
        sbAct != ExplorerActionId::None) {
        return {sbAct, -1, 0};
    }

    // Main Thumbnail Grid scrollbar (up/down arrows + track).
    if (const ExplorerActionId sbAct = mapScrollbarHit(
                r.gridScrollbar.hitTest(px, py),
                ExplorerActionId::GridScrollbarUp,
                ExplorerActionId::GridScrollbarDown,
                ExplorerActionId::GridScrollbar);
        sbAct != ExplorerActionId::None) {
        return {sbAct, -1, 0};
    }

    // Left Navigation pane rows.
    if (r.navPane.valid() && r.navPane.contains(px, py)) {
        const float relY = (py - r.navPane.y0 - dip(6.0f, r.dpiScale)) + state.navScrollY;
        if (relY >= 0.0f && r.navRowHeight > 1.0f) {
            const int rowIdx = static_cast<int>(std::floor(relY / r.navRowHeight));
            if (rowIdx >= 0 && static_cast<size_t>(rowIdx) < state.navRows.size()) {
                const ExplorerNavRow& row = state.navRows[static_cast<size_t>(rowIdx)];
                const float indent = dip(10.0f + static_cast<float>(row.depth) * 14.0f, r.dpiScale);
                const float chevX1 = r.navPane.x0 + indent + dip(18.0f, r.dpiScale);
                if (row.hasChildren && px >= r.navPane.x0 + indent - dip(4.0f, r.dpiScale) && px <= chevX1) {
                    return {ExplorerActionId::NavTreeToggleExpand, rowIdx, row.nodeId};
                }
                return {ExplorerActionId::NavTreeActivate, rowIdx, row.nodeId};
            }
        }
        return {};
    }

    // Status bar buttons.
    if (r.statusThumbMinus.contains(px, py)) return {ExplorerActionId::CmdThumbSmaller, -1, 0};
    if (r.statusThumbPlus.contains(px, py)) return {ExplorerActionId::CmdThumbLarger, -1, 0};

    if (r.gridRect.contains(px, py)) {
        return {ExplorerActionId::GridArea, -1, 0};
    }
    return {};
}

platform::ChromeHit hitTestExplorerWindowChrome(
        const ExplorerRegions& r,
        const ExplorerUiState& state,
        const float px, const float py) {
    if (!state.maximized) {
        const float edge = dip(RESIZE_EDGE_DIP, r.dpiScale);
        const bool onLeft = px < edge;
        const bool onRight = px >= static_cast<float>(r.fbWidth) - edge;
        const bool onTop = py < edge;
        const bool onBottom = py >= static_cast<float>(r.fbHeight) - edge;
        if (onTop && onLeft) return platform::ChromeHit::ResizeTopLeft;
        if (onTop && onRight) return platform::ChromeHit::ResizeTopRight;
        if (onBottom && onLeft) return platform::ChromeHit::ResizeBottomLeft;
        if (onBottom && onRight) return platform::ChromeHit::ResizeBottomRight;
        if (onLeft) return platform::ChromeHit::ResizeLeft;
        if (onRight) return platform::ChromeHit::ResizeRight;
        if (onTop) return platform::ChromeHit::ResizeTop;
        if (onBottom) return platform::ChromeHit::ResizeBottom;
    }

    if (!state.chromeVisible) {
        return platform::ChromeHit::Client;
    }

    const ExplorerHitResult hit = hitTestExplorerUi(r, state, px, py);
    if (hit.action == ExplorerActionId::CaptionDrag) return platform::ChromeHit::Caption;
    return platform::ChromeHit::Client;
}

void buildExplorerUiMesh(
        const ExplorerRegions& r,
        const ExplorerTheme& theme,
        const ExplorerUiState& state,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices) {
    outVertices.clear();
    outIndices.clear();
    if (r.fbWidth <= 0 || r.fbHeight <= 0) return;
    outVertices.reserve(2048);
    outIndices.reserve(3072);

    UiMeshBuilder mb(r.fbWidth, r.fbHeight, outVertices, outIndices);
    const float s = r.dpiScale;
    const float stroke1 = std::max(1.0f, std::round(1.1f * s));
    const float stroke12 = std::max(1.2f, 1.35f * s);

    if (state.chromeVisible) {
        // 1. Background bands (leave r.gridRect completely transparent so GPU thumb grid renders inside!).
        mb.rect(r.titleBar, theme.titleBarBg);
        mb.rect(r.addressBar, theme.activeTabBg);
        mb.rect(r.commandBar, theme.commandBarBg);
        if (r.navPane.valid()) {
            mb.rect(r.navPane, theme.navPaneBg);
        }
        mb.rect(r.statusBar, theme.statusBarBg);

        // Crisp 1px Win11 separators between bands (no horizontal line across bottom of nav/grid above status bar).
        mb.rect(r.addressBar.x0, r.addressBar.y1, r.addressBar.x1, r.addressBar.y1 + 1.0f, theme.separator);
        mb.rect(r.commandBar.x0, r.commandBar.y1, r.commandBar.x1, r.commandBar.y1 + 1.0f, theme.separator);
        if (r.navPane.valid()) {
            mb.rect(r.navPane.x1, r.navPane.y0, r.navPane.x1 + 1.0f, r.navPane.y1, theme.subtleDivider);
        }

        // 2. Tabs in Title Bar (draw non-dragged tabs first, then dragged tab on top so it slides cleanly).
        const float tabRad = dip(6.0f, s);
        const float iconSz = dip(16.0f, s);
        auto drawTab = [&](const size_t i, const float offsetX, const bool lifted) {
            const ExplorerTabView& tab = state.tabs[i];
            const UiRect baseR = r.tabRects[i];
            const UiRect tr{baseR.x0 + offsetX, baseR.y0, baseR.x1 + offsetX, baseR.y1};
            const UiRect baseClose = r.tabCloseRects[i];
            const UiRect closeR{baseClose.x0 + offsetX, baseClose.y0, baseClose.x1 + offsetX, baseClose.y1};
            const bool tabHovered = (state.hovered.action == ExplorerActionId::TabSelect ||
                                     state.hovered.action == ExplorerActionId::TabClose) &&
                                    state.hovered.index == static_cast<int>(i);
            if (tab.active || lifted) {
                // Active tab merges smoothly into the address bar band below.
                mb.rect(tr.x0, tr.y0, tr.x1, tr.y1 + tabRad, theme.activeTabBg, tabRad);
                if (lifted) {
                    mb.rect(tr.x0, tr.y0, tr.x1, tr.y1, theme.accent, tabRad, 1.0f);
                }
            } else if (tabHovered) {
                mb.rect(tr.x0, tr.y0, tr.x1, tr.y1 - dip(2.0f, s), theme.tabHoverBg, tabRad);
            } else if (i + 1 < state.tabs.size() && !state.tabs[i + 1].active) {
                mb.rect(tr.x1, tr.y0 + dip(7.0f, s), tr.x1 + 1.0f, tr.y1 - dip(7.0f, s), theme.separator);
            }

            float textX = tr.x0 + dip(10.0f, s);
            const float cy = (tr.y0 + tr.y1) * 0.5f;
            if (tab.iconLayer >= 0 && textX + iconSz <= tr.x1 - dip(4.0f, s)) {
                mb.iconQuad(textX, cy - iconSz * 0.5f, textX + iconSz, cy + iconSz * 0.5f, tab.iconLayer);
                textX += iconSz + dip(7.0f, s);
            }
            const float labelRight = closeR.valid() ? (closeR.x0 - dip(4.0f, s)) : (tr.x1 - dip(4.0f, s));
            const float maxLabelW = std::max(0.0f, labelRight - textX);
            if (maxLabelW > dip(4.0f, s)) {
                const std::string label = font.truncateToWidth(tab.title, UiFontSize::Regular, maxLabelW);
                mb.text(font, label, UiFontSize::Regular, textX, tr.y0, tr.height(), true,
                        tab.active ? theme.textPrimary : theme.textSecondary, &tr);
            }

            if (closeR.valid()) {
                const bool closeHover = !lifted &&
                                        state.hovered.action == ExplorerActionId::TabClose &&
                                        state.hovered.index == static_cast<int>(i);
                if (closeHover) {
                    mb.rect(closeR, theme.itemHover, dip(4.0f, s));
                }
                if (tab.active || tabHovered || closeHover) {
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
        for (size_t i = 0; i < state.tabs.size() && i < r.tabRects.size(); i++) {
            if (static_cast<int>(i) == dragIdx) continue;
            drawTab(i, 0.0f, false);
        }
        if (dragIdx >= 0 && static_cast<size_t>(dragIdx) < state.tabs.size() &&
            static_cast<size_t>(dragIdx) < r.tabRects.size()) {
            const UiRect& baseR = r.tabRects[static_cast<size_t>(dragIdx)];
            const float stripLeft = r.tabRects.front().x0;
            const float stripRight = r.tabRects.back().x1;
            const float minOff = stripLeft - baseR.x0;
            const float maxOff = std::max(minOff, stripRight - baseR.x1);
            const float clampedOffsetX = std::clamp(state.draggingTabOffsetX, minOff, maxOff);
            drawTab(static_cast<size_t>(dragIdx), clampedOffsetX,
                    std::abs(clampedOffsetX) > dip(3.0f, s));
        }

        // "+" new tab button.
        if (r.newTabRect.valid()) {
            if (state.hovered.action == ExplorerActionId::TabNew) {
                mb.rect(r.newTabRect, theme.itemHover, dip(4.0f, s));
            }
            const float px = (r.newTabRect.x0 + r.newTabRect.x1) * 0.5f;
            const float py = (r.newTabRect.y0 + r.newTabRect.y1) * 0.5f;
            if (font.hasIconFont()) {
                mb.iconGlyph(font, 0xE710, dip(12.0f, s), px, py, theme.iconDefault);
            } else {
                drawPlus(mb, px, py, dip(5.5f, s), stroke1, theme.iconDefault);
            }
        }

        // Window caption buttons (Min / Max / Close) with hover & pressed feedback.
        auto drawCapBg = [&](const UiRect& br, const ExplorerActionId act, const ThemeColor hovCol, const ThemeColor pressCol) {
            const bool isPressed = state.pressed.action == act && state.hovered.action == act;
            if (isPressed) mb.rect(br, pressCol);
            else if (state.hovered.action == act) mb.rect(br, hovCol);
        };
        drawCapBg(r.btnMinimize, ExplorerActionId::CaptionMinimize, theme.itemHover, theme.itemPressed);
        drawCapBg(r.btnMaximize, ExplorerActionId::CaptionMaximize, theme.itemHover, theme.itemPressed);
        drawCapBg(r.btnClose, ExplorerActionId::CaptionClose, theme.closeHoverBg, theme.closePressedBg);

        {
            const float cx = (r.btnMinimize.x0 + r.btnMinimize.x1) * 0.5f;
            const float cy = (r.btnMinimize.y0 + r.btnMinimize.y1) * 0.5f;
            if (font.hasIconFont()) {
                mb.iconGlyph(font, 0xE921, dip(10.5f, s), cx, cy, theme.iconDefault);
            } else {
                mb.rect(cx - dip(5.0f, s), cy, cx + dip(5.0f, s), cy + stroke1, theme.iconDefault);
            }
        }
        {
            const float cx = (r.btnMaximize.x0 + r.btnMaximize.x1) * 0.5f;
            const float cy = (r.btnMaximize.y0 + r.btnMaximize.y1) * 0.5f;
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
            const float cx = (r.btnClose.x0 + r.btnClose.x1) * 0.5f;
            const float cy = (r.btnClose.y0 + r.btnClose.y1) * 0.5f;
            const ThemeColor closeCol = (state.hovered.action == ExplorerActionId::CaptionClose)
                    ? ThemeColor{255, 255, 255, 255} : theme.iconDefault;
            if (font.hasIconFont()) {
                mb.iconGlyph(font, 0xE8BB, dip(10.5f, s), cx, cy, closeCol);
            } else {
                mb.drawCloseX(cx, cy, dip(4.8f, s), stroke1, closeCol);
            }
        }

        // 3. Address Bar (Back, Forward, Up, Refresh, Breadcrumb Pill, Placeholder Search Pill).
        const float navIconSize = dip(15.5f, s);
        const float navFallbackRadius = dip(7.0f, s);
        auto drawNavBtn = [&](const UiRect& br, const ExplorerActionId act, const bool enabled,
                              const uint32_t fluentCp, auto drawFallback) {
            if (enabled && state.hovered.action == act) {
                mb.rect(br, theme.itemHover, dip(4.0f, s));
            }
            const float cx = (br.x0 + br.x1) * 0.5f;
            const float cy = (br.y0 + br.y1) * 0.5f;
            const ThemeColor col = enabled ? theme.iconDefault : theme.textDisabled;
            if (font.hasIconFont()) {
                mb.iconGlyph(font, fluentCp, navIconSize, cx, cy, col);
            } else {
                drawFallback(cx, cy, navFallbackRadius, stroke12, col);
            }
        };
        drawNavBtn(r.btnBack, ExplorerActionId::NavBack, state.canGoBack, 0xE72B,
                [&](float cx, float cy, float rad, float st, ThemeColor c) { drawArrowLeft(mb, cx, cy, rad, st, c); });
        drawNavBtn(r.btnForward, ExplorerActionId::NavForward, state.canGoForward, 0xE72A,
                [&](float cx, float cy, float rad, float st, ThemeColor c) { drawArrowRight(mb, cx, cy, rad, st, c); });
        drawNavBtn(r.btnUp, ExplorerActionId::NavUp, state.canGoUp, 0xE74A,
                [&](float cx, float cy, float rad, float st, ThemeColor c) { drawArrowUp(mb, cx, cy, rad, st, c); });
        drawNavBtn(r.btnRefresh, ExplorerActionId::NavRefresh, true, 0xE72C,
                [&](float cx, float cy, float rad, float st, ThemeColor c) { drawRefresh(mb, cx, cy, rad, st, c); });

        // Breadcrumb pill.
        const float pillRad = dip(5.0f, s);
        mb.rect(r.addressPill, theme.addressPillBg, pillRad);
        mb.rect(r.addressPill, theme.addressPillBorder, pillRad, 1.0f);

        bool drewLeadingEllipsis = false;
        for (size_t i = 0; i < state.breadcrumbs.size() && i < r.breadcrumbRects.size(); i++) {
            const UiRect& seg = r.breadcrumbRects[i];
            if (!seg.valid()) {
                if (i == 0 && !drewLeadingEllipsis) {
                    drewLeadingEllipsis = true;
                    mb.text(font, "...", UiFontSize::Regular,
                            r.addressPill.x0 + dip(10.0f, s), r.addressPill.y0, r.addressPill.height(),
                            true, theme.textSecondary, &r.addressPill);
                }
                continue;
            }
            const bool segHover = state.hovered.action == ExplorerActionId::BreadcrumbClick &&
                                  state.hovered.index == static_cast<int>(i);
            if (segHover) {
                mb.rect(seg, theme.itemHover, dip(4.0f, s));
            }
            const bool isLast = (i + 1 == state.breadcrumbs.size());
            const std::string txt = font.truncateToWidth(
                    state.breadcrumbs[i].label, UiFontSize::Regular, std::max(0.0f, seg.width() - dip(8.0f, s)));
            mb.text(font, txt, UiFontSize::Regular,
                    seg.x0 + dip(6.0f, s), seg.y0, seg.height(), true,
                    isLast ? theme.textPrimary : theme.textSecondary, &seg);
            if (!isLast && i + 1 < r.breadcrumbRects.size() && r.breadcrumbRects[i + 1].valid()) {
                const float chevCx = seg.x1 + dip(7.0f, s);
                if (chevCx + dip(4.0f, s) <= r.addressPill.x1 - dip(4.0f, s)) {
                    if (font.hasIconFont()) {
                        mb.iconGlyph(font, 0xE76C, dip(9.5f, s), chevCx,
                                (seg.y0 + seg.y1) * 0.5f, theme.iconMuted, &r.addressPill);
                    } else {
                        drawChevronRight(mb, chevCx, (seg.y0 + seg.y1) * 0.5f,
                                dip(3.4f, s), stroke1, theme.iconMuted);
                    }
                }
            }
        }

        // Live Instant Filter Search box (Ctrl+F or click to filter current folder at 60fps).
        if (r.searchPill.valid()) {
            const ThemeColor pillBorder = state.searchFocused ? theme.accent : theme.addressPillBorder;
            mb.rect(r.searchPill, theme.addressPillBg, pillRad);
            mb.rect(r.searchPill, pillBorder, pillRad, state.searchFocused ? std::max(1.2f, dip(1.4f, s)) : 1.0f);

            const float textX = r.searchPill.x0 + dip(EXPLORER_SEARCH_PAD_LEFT_DIP, s);
            const float textRight = r.searchPill.x1 - dip(EXPLORER_SEARCH_PAD_RIGHT_DIP, s);
            const float availW = std::max(0.0f, textRight - textX);
            const UiRect textClip{textX, r.searchPill.y0 + 1.0f, std::max(textX, textRight), r.searchPill.y1 - 1.0f};

            if (state.searchQuery.empty() && !state.searchFocused) {
                const std::string placeholder = font.truncateToWidth(
                        "Filter " + (state.activeFolderName.empty() ? "folder" : state.activeFolderName) + " (Ctrl+F)",
                        UiFontSize::Regular, availW);
                mb.text(font, placeholder, UiFontSize::Regular,
                        textX, r.searchPill.y0, r.searchPill.height(),
                        true, theme.textSecondary, &textClip);
            } else {
                const UiTextInput searchView{
                    state.searchQuery,
                    std::min(state.searchCaretPos, state.searchQuery.size()),
                    std::min(state.searchSelAnchor, state.searchQuery.size()),
                };
                const float scrollX = searchView.computeScrollX(
                        font, UiFontSize::Regular, availW, dip(EXPLORER_SEARCH_CARET_MARGIN_DIP, s));
                const float caretAdvance = font.measureWidth(
                        searchView.text.substr(0, searchView.caretByte), UiFontSize::Regular);

                if (!searchView.text.empty()) {
                    if (state.searchFocused && searchView.hasSelection() && textClip.valid()) {
                        const float sx0 = textX + font.measureWidth(
                                searchView.text.substr(0, searchView.selMin()), UiFontSize::Regular) - scrollX;
                        const float sx1 = textX + font.measureWidth(
                                searchView.text.substr(0, searchView.selMax()), UiFontSize::Regular) - scrollX;
                        const float cx0 = std::clamp(sx0, textClip.x0, textClip.x1);
                        const float cx1 = std::clamp(sx1, textClip.x0, textClip.x1);
                        if (cx1 > cx0) {
                            const ThemeColor selBg = withAlphaScale(theme.accent, theme.darkMode ? 0.38f : 0.30f);
                            const float selH = std::min(r.searchPill.height() - dip(8.0f, s),
                                    font.lineHeight(UiFontSize::Regular) + dip(2.0f, s));
                            const float selY0 = (r.searchPill.y0 + r.searchPill.y1 - selH) * 0.5f;
                            mb.rect(cx0, selY0, cx1, selY0 + selH, selBg, dip(2.0f, s));
                        }
                    }
                    mb.text(font, searchView.text, UiFontSize::Regular,
                            textX - scrollX, r.searchPill.y0, r.searchPill.height(),
                            true, theme.textPrimary, &textClip);
                } else {
                    const std::string hint = font.truncateToWidth("Type to filter...", UiFontSize::Regular, availW);
                    mb.text(font, hint, UiFontSize::Regular,
                            textX, r.searchPill.y0, r.searchPill.height(),
                            true, theme.textSecondary, &textClip);
                }
                if (state.searchFocused && state.searchCaretVisible && textClip.valid()) {
                    const float caretX = std::clamp(textX + caretAdvance - scrollX, textX, textRight);
                    const float caretH = std::min(r.searchPill.height() - dip(10.0f, s), font.lineHeight(UiFontSize::Regular));
                    const float caretY0 = (r.searchPill.y0 + r.searchPill.y1 - caretH) * 0.5f;
                    mb.rect(caretX, caretY0, caretX + std::max(1.2f, dip(1.4f, s)), caretY0 + caretH, theme.textPrimary);
                }
            }

            if (r.searchClearRect.valid()) {
                const bool clrHov = (state.hovered.action == ExplorerActionId::SearchClear);
                if (clrHov) {
                    mb.rect(r.searchClearRect, theme.itemHover, dip(4.0f, s));
                }
                const float xcx = (r.searchClearRect.x0 + r.searchClearRect.x1) * 0.5f;
                const float xcy = (r.searchClearRect.y0 + r.searchClearRect.y1) * 0.5f;
                mb.drawCloseX(xcx, xcy, dip(4.0f, s), stroke12, clrHov ? theme.textPrimary : theme.iconMuted);
            } else {
                const float scx = r.searchPill.x1 - dip(16.0f, s);
                const float scy = (r.searchPill.y0 + r.searchPill.y1) * 0.5f;
                if (font.hasIconFont()) {
                    mb.iconGlyph(font, 0xE721, dip(13.5f, s), scx, scy, state.searchFocused ? theme.accent : theme.iconMuted);
                } else {
                    drawMagnifier(mb, scx, scy, dip(6.0f, s), stroke12, state.searchFocused ? theme.accent : theme.iconMuted);
                }
            }
        }

        // 4. Command Bar buttons & subtle Win11 group separators.
        for (const float sx : r.commandSeparatorsX) {
            mb.rect(sx, r.commandBar.y0 + dip(10.0f, s), sx + 1.0f, r.commandBar.y1 - dip(10.0f, s), theme.separator);
        }
        for (size_t i = 0; i < r.commandButtons.size(); i++) {
            const auto& btn = r.commandButtons[i];
            const bool hov = btn.enabled && state.hovered.action == btn.action &&
                             state.hovered.index == static_cast<int>(i);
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

        // 5. Left Windows Shell Namespace Navigation Tree.
        if (r.navPane.valid()) {
            const float padTop = dip(6.0f, s);
            const float rowPadX = dip(6.0f, s);
            const float rowRight = r.navScrollbarTrack.valid()
                    ? (r.navScrollbarTrack.x0 - dip(4.0f, s))
                    : (r.navPane.x1 - dip(6.0f, s));
            const float navIconSz = dip(16.0f, s);
            const UiRect navClip{r.navPane.x0, r.navPane.y0, rowRight, r.navPane.y1};

            for (size_t i = 0; i < state.navRows.size(); i++) {
                const ExplorerNavRow& row = state.navRows[i];
                const float y0 = r.navPane.y0 + padTop + static_cast<float>(i) * r.navRowHeight - state.navScrollY;
                const float y1 = y0 + r.navRowHeight;
                if (y1 <= r.navPane.y0 || y0 >= r.navPane.y1) continue;

                const UiRect rowRect{
                    r.navPane.x0 + rowPadX,
                    std::max(y0, r.navPane.y0),
                    rowRight,
                    std::min(y1, r.navPane.y1)
                };
                if (!rowRect.valid()) continue;

                const bool isHov = (state.hovered.action == ExplorerActionId::NavTreeActivate ||
                                    state.hovered.action == ExplorerActionId::NavTreeToggleExpand) &&
                                   state.hovered.index == static_cast<int>(i);
                if (row.selected) {
                    mb.rect(rowRect, theme.itemSelected, dip(4.0f, s));
                } else if (isHov) {
                    mb.rect(rowRect, theme.itemHover, dip(4.0f, s));
                }

                const float cy = (y0 + y1) * 0.5f;
                const float indent = dip(10.0f + static_cast<float>(row.depth) * 14.0f, s);
                const float chevCx = r.navPane.x0 + indent + dip(6.0f, s);
                if (row.hasChildren) {
                    if (font.hasIconFont()) {
                        mb.iconGlyph(font, row.expanded ? 0xE70D : 0xE76C, dip(9.5f, s), chevCx, cy, theme.iconMuted, &navClip);
                    } else if (cy >= r.navPane.y0 + dip(4.0f, s) && cy <= r.navPane.y1 - dip(4.0f, s) &&
                               chevCx + dip(4.0f, s) <= rowRight) {
                        if (row.expanded) {
                            mb.drawChevronDown(chevCx, cy, dip(3.5f, s), stroke1, theme.iconMuted);
                        } else {
                            drawChevronRight(mb, chevCx, cy, dip(3.5f, s), stroke1, theme.iconMuted);
                        }
                    }
                }

                float contentX = r.navPane.x0 + indent + dip(18.0f, s);
                if (row.iconLayer >= 0 && cy - navIconSz * 0.5f >= r.navPane.y0 && cy + navIconSz * 0.5f <= r.navPane.y1 &&
                    contentX + navIconSz <= rowRight) {
                    mb.iconQuad(contentX, cy - navIconSz * 0.5f, contentX + navIconSz, cy + navIconSz * 0.5f, row.iconLayer);
                }
                contentX += navIconSz + dip(8.0f, s);

                const float pinReserve = row.isPinned ? dip(20.0f, s) : dip(6.0f, s);
                const float textMaxW = std::max(0.0f, rowRight - contentX - pinReserve);
                const std::string label = font.truncateToWidth(row.label, UiFontSize::Regular, textMaxW);
                mb.text(font, label, UiFontSize::Regular, contentX, y0, r.navRowHeight, true,
                        theme.textPrimary, &navClip);

                if (row.isPinned) {
                    if (font.hasIconFont()) {
                        mb.iconGlyph(font, 0xE718, dip(11.0f, s), rowRight - dip(10.0f, s), cy, theme.iconMuted, &navClip);
                    } else if (cy >= r.navPane.y0 + dip(5.0f, s) && cy <= r.navPane.y1 - dip(5.0f, s)) {
                        drawPin(mb, rowRight - dip(10.0f, s), cy, dip(4.4f, s), stroke1, theme.iconMuted);
                    }
                }
            }

            r.navScrollbar.draw(mb, font, theme, s, state.navScrollbarDragging,
                    hoveredScrollbarPart(state.hovered.action,
                            ExplorerActionId::NavScrollbarUp,
                            ExplorerActionId::NavScrollbarDown,
                            ExplorerActionId::NavScrollbar));
        }

        // 6. Status Bar (same Regular font size as file navigation, optically centered via UiFontAtlas).
        const float statusTextTop = r.statusBar.y0;
        const float rw = state.statusRightText.empty()
                ? 0.0f
                : font.measureText(state.statusRightText, UiFontSize::Regular).width;
        const float statusLeftX = r.statusBar.x0 + dip(12.0f, s);
        const float statusLeftRightLimit = r.statusThumbMinus.x0 - dip(18.0f, s) - rw;
        const std::string leftStatus = font.truncateToWidth(
                state.statusLeftText, UiFontSize::Regular, std::max(0.0f, statusLeftRightLimit - statusLeftX));
        mb.text(font, leftStatus, UiFontSize::Regular,
                statusLeftX, statusTextTop, r.statusBar.height(), true,
                theme.textPrimary, &r.statusBar);

        if (state.hovered.action == ExplorerActionId::CmdThumbSmaller && r.statusThumbMinus.valid()) {
            mb.rect(r.statusThumbMinus, theme.itemHover, dip(3.0f, s));
        }
        if (state.hovered.action == ExplorerActionId::CmdThumbLarger && r.statusThumbPlus.valid()) {
            mb.rect(r.statusThumbPlus, theme.itemHover, dip(3.0f, s));
        }
        mb.rect(r.statusThumbMinus.x0 + dip(6.0f, s), (r.statusThumbMinus.y0 + r.statusThumbMinus.y1) * 0.5f,
                r.statusThumbMinus.x1 - dip(6.0f, s), (r.statusThumbMinus.y0 + r.statusThumbMinus.y1) * 0.5f + stroke1,
                theme.iconDefault);
        drawPlus(mb, (r.statusThumbPlus.x0 + r.statusThumbPlus.x1) * 0.5f,
                (r.statusThumbPlus.y0 + r.statusThumbPlus.y1) * 0.5f,
                dip(4.0f, s), stroke1, theme.iconDefault);

        if (!state.statusRightText.empty()) {
            mb.text(font, state.statusRightText, UiFontSize::Regular,
                    r.statusThumbMinus.x0 - dip(10.0f, s) - rw, statusTextTop, r.statusBar.height(),
                    true, theme.textPrimary, &r.statusBar);
        }
    }

    // Main Thumbnail Grid scrollbar (slim Win11 style with top/bottom arrows, no track background).
    r.gridScrollbar.draw(mb, font, theme, s, state.gridScrollbarDragging,
            hoveredScrollbarPart(state.hovered.action,
                    ExplorerActionId::GridScrollbarUp,
                    ExplorerActionId::GridScrollbarDown,
                    ExplorerActionId::GridScrollbar));

    // 7. Auto-contrast filename overlays on visible tiles inside r.gridRect (works in BOTH Explorer & Minimal modes!).
    if (state.captionsVisible && !state.visibleCaptions.empty() && r.gridRect.valid()) {
        const float padX = dip(6.0f, s);
        const float padBottom = dip(5.0f, s);
        const float capH = font.textHeight(UiFontSize::Small);
        for (const ExplorerTileCaption& cap : state.visibleCaptions) {
            const float tileW = cap.x1 - cap.x0;
            const float tileH = cap.y1 - cap.y0;
            if (tileW < dip(40.0f, s) || tileH < capH + padBottom * 2.0f) continue;

            const std::string truncated = font.truncateToWidth(cap.label, UiFontSize::Small, tileW - padX * 2.0f);
            if (truncated.empty()) continue;

            const UiTextBounds capBounds = font.measureText(truncated, UiFontSize::Small);
            const float tx = std::round(cap.x0 + (tileW - capBounds.width) * 0.5f);
            const float ty = std::round(cap.y1 - padBottom - capBounds.height);

            // Auto-contrast: white text + dark 1px shadow on dark bottoms; black text + light 1px shadow on light bottoms.
            const ThemeColor textCol = cap.bottomIsLight ? ThemeColor{14, 14, 16, 255} : ThemeColor{250, 250, 252, 255};
            const ThemeColor shadowCol = cap.bottomIsLight ? ThemeColor{255, 255, 255, 165} : ThemeColor{0, 0, 0, 190};

            mb.text(font, truncated, UiFontSize::Small, tx + 1.0f, ty + 1.0f, capBounds.height, false, shadowCol, &r.gridRect);
            mb.text(font, truncated, UiFontSize::Small, tx, ty, capBounds.height, false, textCol, &r.gridRect);
        }
    }

    // 7a. Top-right TV episode bold title + season/episode screen-space overlays (video files only).
    if (!state.visibleTvOverlays.empty() && r.gridRect.valid()) {
        const float padRight = dip(8.0f, s);
        const float padTop = dip(7.0f, s);
        const float titleLineGap = dip(2.0f, s);
        const float subGap = dip(4.0f, s);
        const float capHSmall = font.textHeight(UiFontSize::Small);
        const float bottomReserve = state.captionsVisible ? (capHSmall + dip(10.0f, s)) : dip(8.0f, s);
        const float starSize = std::clamp(static_cast<float>(state.thumbCellSize) * 0.14f, 18.0f, 30.0f);

        auto wrapTitleTwoLines = [&](const std::string& title, const UiFontSize sz,
                                     const float maxW, const bool allowTwoLines) -> std::vector<std::string> {
            if (font.measureText(title, sz).width <= maxW) {
                return {title};
            }
            if (allowTwoLines) {
                size_t bestSpace = std::string::npos;
                for (size_t i = 0; i < title.size(); i++) {
                    if (title[i] == ' ' && i > 0 && i + 1 < title.size()) {
                        if (font.measureText(title.substr(0, i), sz).width <= maxW) {
                            bestSpace = i;
                        } else {
                            break;
                        }
                    }
                }
                if (bestSpace != std::string::npos) {
                    const std::string l1 = title.substr(0, bestSpace);
                    const std::string l2 = font.truncateToWidth(title.substr(bestSpace + 1), sz, maxW);
                    if (!l1.empty() && !l2.empty()) {
                        return {l1, l2};
                    }
                }
            }
            const std::string single = font.truncateToWidth(title, sz, maxW);
            return single.empty() ? std::vector<std::string>{} : std::vector<std::string>{single};
        };

        for (const ExplorerTileTvOverlay& ov : state.visibleTvOverlays) {
            if (ov.title.empty()) continue;
            const float tileW = ov.x1 - ov.x0;
            const float tileH = ov.y1 - ov.y0;
            if (tileW < dip(96.0f, s) || tileH < dip(64.0f, s)) continue;

            // Avoid colliding with top-right multi-select badge or favorite star when present.
            float rightInset = padRight;
            if (ov.isSelectedMulti) {
                rightInset = std::max(rightInset, dip(7.0f, s) + dip(20.0f, s) + dip(6.0f, s));
            }
            if (ov.isStarred) {
                rightInset = std::max(rightInset, 6.0f + starSize + dip(5.0f, s));
            }

            // Avoid colliding with the top-left 2/3-height mini-poster on widescreen scene cards.
            float leftInset = dip(8.0f, s);
            if (ov.hasCornerPoster && tileW > tileH * 1.15f) {
                leftInset = std::max(leftInset, std::min(tileW * 0.42f, tileH * 0.56f));
            }

            const float rightEdge = ov.x1 - rightInset;
            const float leftEdge = ov.x0 + leftInset;
            const float maxTextW = rightEdge - leftEdge;
            if (maxTextW < dip(40.0f, s)) continue;

            const UiFontSize titleSize = (maxTextW >= dip(96.0f, s) && tileH >= dip(100.0f, s))
                    ? UiFontSize::MediumBold
                    : UiFontSize::RegularBold;
            const UiFontSize subSize = UiFontSize::Small;
            const UiTextBounds titleMetrics = font.measureText("Ag", titleSize);
            const UiTextBounds subMetrics = font.measureText("Ag", subSize);
            const float titleH = titleMetrics.height;
            const float titleStep = titleMetrics.lineHeight + titleLineGap;
            const float subH = subMetrics.height;

            std::string subText;
            if (!ov.subtitleLong.empty()) {
                if (font.measureText(ov.subtitleLong, subSize).width <= maxTextW) {
                    subText = ov.subtitleLong;
                } else if (!ov.subtitleShort.empty() && font.measureText(ov.subtitleShort, subSize).width <= maxTextW) {
                    subText = ov.subtitleShort;
                } else {
                    const std::string& base = !ov.subtitleShort.empty() ? ov.subtitleShort : ov.subtitleLong;
                    subText = font.truncateToWidth(base, subSize, maxTextW);
                }
            }

            const float maxAvailH = (ov.y1 - bottomReserve) - (ov.y0 + padTop);
            const bool allowTwoTitleLines = (tileH >= dip(115.0f, s));
            std::vector<std::string> titleLines = wrapTitleTwoLines(ov.title, titleSize, maxTextW, allowTwoTitleLines);
            if (titleLines.empty()) continue;

            auto computeBlockHeight = [&](const size_t numTitleLines) {
                float h = (numTitleLines > 1)
                        ? (static_cast<float>(numTitleLines - 1) * titleStep + titleH)
                        : titleH;
                if (!subText.empty()) h += subGap + subH;
                return h;
            };

            float blockH = computeBlockHeight(titleLines.size());
            if (blockH > maxAvailH && titleLines.size() > 1) {
                titleLines = wrapTitleTwoLines(ov.title, titleSize, maxTextW, false);
                if (titleLines.empty()) continue;
                blockH = computeBlockHeight(titleLines.size());
            }
            if (blockH > maxAvailH) continue;

            const float topY = std::round(ov.y0 + padTop);
            if (rightEdge <= r.gridRect.x0 || leftEdge >= r.gridRect.x1 ||
                topY + blockH <= r.gridRect.y0 || topY >= r.gridRect.y1) {
                continue;
            }

            const ThemeColor titleCol{252, 253, 255, 255};
            const ThemeColor titleShadowSoft{0, 0, 0, 150};
            const ThemeColor titleShadowCore{0, 0, 0, 230};
            const ThemeColor subCol{236, 240, 246, 250};
            const ThemeColor subShadow{0, 0, 0, 215};

            float curY = topY;
            for (size_t li = 0; li < titleLines.size(); li++) {
                const float lw = font.measureText(titleLines[li], titleSize).width;
                const float tx = std::round(rightEdge - lw);
                const float ty = std::round(curY);
                mb.text(font, titleLines[li], titleSize, tx + 1.0f, ty + 2.0f, titleH, false, titleShadowSoft, &r.gridRect);
                mb.text(font, titleLines[li], titleSize, tx + 1.0f, ty + 1.0f, titleH, false, titleShadowCore, &r.gridRect);
                mb.text(font, titleLines[li], titleSize, tx, ty, titleH, false, titleCol, &r.gridRect);
                curY += (li + 1 < titleLines.size()) ? titleStep : titleH;
            }

            if (!subText.empty()) {
                curY += subGap;
                const float subW = font.measureText(subText, subSize).width;
                const float sx = std::round(rightEdge - subW);
                const float sy = std::round(curY);
                mb.text(font, subText, subSize, sx + 1.0f, sy + 1.0f, subH, false, subShadow, &r.gridRect);
                mb.text(font, subText, subSize, sx, sy, subH, false, subCol, &r.gridRect);
            }
        }
    }

    // Checkmark badge on each selected tile, so a selection of several items is easy to see on any picture.
    if (state.selectedCount > 1) {
        const float side = dip(20.0f, s);
        const float inset = dip(7.0f, s);
        const ThemeColor fill = theme.accent;
        const bool lightFill = (fill.r * 299 + fill.g * 587 + fill.b * 114) / 1000 > 150;
        const ThemeColor checkCol = lightFill ? ThemeColor{14, 14, 16, 255} : ThemeColor{255, 255, 255, 255};
        for (const UiRect& tile : state.visibleSelectedTiles) {
            const UiRect badge{tile.x1 - inset - side, tile.y0 + inset, tile.x1 - inset, tile.y0 + inset + side};
            if (badge.x0 < tile.x0 || badge.y0 < r.gridRect.y0 || badge.y1 > r.gridRect.y1 || badge.x1 > r.gridRect.x1) {
                continue;  // Tile too small, or the badge is scrolled out of the grid.
            }
            mb.softShadow(badge, 0.0f, dip(1.0f, s), side * 0.5f, dip(5.0f, s), {0, 0, 0, 130});
            mb.rect(badge, fill, side * 0.5f);
            mb.rect(badge, ThemeColor{255, 255, 255, 255}, side * 0.5f, std::max(1.0f, dip(1.5f, s)));
            mb.iconGlyph(font, 0xE73E, dip(11.0f, s),
                    (badge.x0 + badge.x1) * 0.5f, (badge.y0 + badge.y1) * 0.5f, checkCol);
        }
    }

    // 7b. Active Windows 11 toolbar dropdown popup menu (floats above grid & captions).
    if (state.chromeVisible && state.openDropdown != ExplorerDropdownKind::None && r.dropdownRect.valid()) {
        const float menuRad = dip(8.0f, s);
        const ThemeColor menuBg = theme.darkMode ? ThemeColor{38, 38, 42, 252} : ThemeColor{252, 252, 253, 252};
        const ThemeColor menuBorder = theme.darkMode ? ThemeColor{68, 68, 74, 255} : ThemeColor{210, 212, 218, 255};
        const ThemeColor itemHov = theme.darkMode ? ThemeColor{255, 255, 255, 18} : ThemeColor{0, 0, 0, 12};

        mb.softShadow(r.dropdownRect, dip(2.0f, s), dip(6.0f, s), menuRad, dip(22.0f, s), {0, 0, 0, 125});
        mb.softShadow(r.dropdownRect, dip(0.5f, s), dip(2.0f, s), menuRad, dip(7.0f, s), {0, 0, 0, 85});
        mb.rect(r.dropdownRect, menuBg, menuRad);

        for (size_t i = 0; i < r.dropdownItems.size(); i++) {
            const auto& it = r.dropdownItems[i];
            const UiRect itemClip{
                std::max(it.rect.x0, r.dropdownRect.x0),
                std::max(it.rect.y0, r.dropdownRect.y0),
                std::min(it.rect.x1, r.dropdownRect.x1),
                std::min(it.rect.y1, r.dropdownRect.y1)
            };
            if (!itemClip.valid()) continue;

            if (it.isSeparator) {
                const float sy = std::round((it.rect.y0 + it.rect.y1) * 0.5f);
                if (sy >= r.dropdownRect.y0 && sy + 1.0f <= r.dropdownRect.y1) {
                    mb.rect(itemClip.x0, sy, itemClip.x1, sy + 1.0f, theme.separator);
                }
                continue;
            }
            if (it.isColorRow) {
                mb.text(font, it.label, UiFontSize::Small,
                        it.rect.x0 + dip(10.0f, s), it.rect.y0 + dip(4.0f, s), dip(16.0f, s), false,
                        theme.textSecondary, &itemClip);
                static constexpr ThemeColor kSwatchColors[10] = {
                    {0, 0, 0, 0},          // 0: Any (ring)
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
                for (size_t c = 0; c < r.dropdownColorRects.size() && c < 10; c++) {
                    const UiRect& sr = r.dropdownColorRects[c];
                    if (!sr.valid() || sr.y0 >= r.dropdownRect.y1 || sr.y1 <= r.dropdownRect.y0 ||
                        sr.x0 >= r.dropdownRect.x1 || sr.x1 <= r.dropdownRect.x0) continue;
                    const float rad = sr.width() * 0.5f;
                    const bool isSel = (state.filterColor == static_cast<int>(c));
                    const bool isHov = (state.hovered.action == ExplorerActionId::DropdownColorSwatch &&
                                        state.hovered.index == static_cast<int>(c));
                    if (c == 0) {
                        // "Any" swatch: clean hollow ring + subtle diagonal slash.
                        mb.rectClipped(sr, isSel ? theme.accent : theme.iconMuted, r.dropdownRect,
                                rad, std::max(1.3f, dip(1.5f, s)));
                        const float pad = dip(4.2f, s);
                        if (sr.y0 + pad >= r.dropdownRect.y0 && sr.y1 - pad <= r.dropdownRect.y1) {
                            mb.line(sr.x0 + pad, sr.y1 - pad, sr.x1 - pad, sr.y0 + pad,
                                    std::max(1.2f, dip(1.3f, s)), isSel ? theme.accent : theme.iconMuted);
                        }
                    } else {
                        mb.rectClipped(sr, kSwatchColors[c], r.dropdownRect, rad);
                        const ThemeColor rim = isSel ? ThemeColor{255, 255, 255, 255}
                                : (isHov ? ThemeColor{215, 218, 224, 220} : ThemeColor{255, 255, 255, 45});
                        mb.rectClipped(sr, rim, r.dropdownRect, rad,
                                isSel ? std::max(1.8f, dip(2.0f, s)) : 1.0f);
                    }
                }
                continue;
            }
            const bool hov = it.enabled &&
                             state.hovered.action == ExplorerActionId::DropdownItem &&
                             state.hovered.index == static_cast<int>(i);
            if (hov) {
                mb.rectClipped(it.rect, itemHov, r.dropdownRect, dip(4.0f, s));
            }
            const float cy = (it.rect.y0 + it.rect.y1) * 0.5f;
            const ThemeColor fg = it.enabled ? theme.textPrimary : theme.textDisabled;
            const float markCx = it.rect.x0 + dip(13.0f, s);
            if (it.checked) {
                if (it.radio) {
                    const float dotR = dip(2.6f, s);
                    mb.rectClipped(markCx - dotR, cy - dotR, markCx + dotR, cy + dotR,
                            theme.accent, r.dropdownRect, dotR);
                } else if (font.hasIconFont()) {
                    mb.iconGlyph(font, 0xE73E, dip(11.0f, s), markCx, cy, theme.accent, &itemClip);
                } else if (cy - dip(3.5f, s) >= r.dropdownRect.y0 && cy + dip(3.5f, s) <= r.dropdownRect.y1) {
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
        mb.rect(r.dropdownRect, menuBorder, menuRad, 1.0f);
    }

    // 8. Custom Windows 11 1px outer window border (always rendered in Explorer/Thumbnail mode when not maximized).
    if (r.borderPx > 0) {
        const ThemeColor borderCol = state.focused ? theme.borderActive : theme.borderInactive;
        const float cornerRad = dip(theme.cornerRadiusDip, s);
        mb.rect(0.0f, 0.0f, static_cast<float>(r.fbWidth), static_cast<float>(r.fbHeight),
                borderCol, cornerRad, static_cast<float>(r.borderPx));
    }
}
