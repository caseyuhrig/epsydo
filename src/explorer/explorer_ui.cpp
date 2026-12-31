#include "explorer/explorer_ui.hpp"

#include <algorithm>
#include <cmath>

namespace {

constexpr float RESIZE_EDGE_DIP = 8.0f;

std::vector<std::string> extractBreadcrumbLabels(const std::vector<ExplorerBreadcrumb>& crumbs) {
    std::vector<std::string> labels;
    labels.reserve(crumbs.size());
    for (const auto& c : crumbs) {
        labels.push_back(c.label);
    }
    return labels;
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
        const Theme& theme,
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

    // Title bar tabs + "+" button + window caption buttons (via generic UiTabBar control).
    const UiTabBarLayout tabLayout = computeUiTabBarLayout(r.titleBar, r.dpiScale, state.tabs.size());
    r.tabRects = tabLayout.tabRects;
    r.tabCloseRects = tabLayout.tabCloseRects;
    r.newTabRect = tabLayout.newTabRect;
    r.btnMinimize = tabLayout.btnMinimize;
    r.btnMaximize = tabLayout.btnMaximize;
    r.btnClose = tabLayout.btnClose;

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
        r.searchClearRect = computeUiSearchClearRect(r.searchPill, r.dpiScale, !state.searchQuery.empty());
    }
    const float addrPillRight = showSearch ? (r.searchPill.x0 - dip(8.0f, r.dpiScale)) : (r.addressBar.x1 - pillPad);
    r.addressPill = {
        ax + dip(6.0f, r.dpiScale), addrCy - pillH * 0.5f,
        std::max(ax + dip(60.0f, r.dpiScale), addrPillRight), addrCy + pillH * 0.5f
    };

    // Breadcrumb clickable rects inside addressPill (via generic UiBreadcrumbBar control).
    r.breadcrumbRects = computeUiBreadcrumbRects(
            r.addressPill, r.dpiScale, extractBreadcrumbLabels(state.breadcrumbs), font);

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

    // Status bar thumb size quick buttons on right (via generic UiStatusBar control).
    const UiStatusBarLayout sbLayout = computeUiStatusBarLayout(r.statusBar, r.dpiScale);
    r.statusThumbMinus = sbLayout.minusBtn;
    r.statusThumbPlus = sbLayout.plusBtn;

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
    if (const int crumbIdx = hitTestUiBreadcrumbs(r.breadcrumbRects, px, py); crumbIdx >= 0) {
        return {ExplorerActionId::BreadcrumbClick, crumbIdx, 0};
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

    // Left Navigation pane rows (via generic UiTreeView hit-testing).
    if (r.navPane.valid() && r.navPane.contains(px, py)) {
        const UiTreeHit treeHit = hitTestUiTreeView(
                r.navPane, r.dpiScale, r.navRowHeight, state.navScrollY, state.navRows, px, py);
        if (treeHit.kind == UiTreeHit::Kind::ToggleExpand) {
            return {ExplorerActionId::NavTreeToggleExpand, treeHit.rowIndex, treeHit.nodeId};
        }
        if (treeHit.kind == UiTreeHit::Kind::Activate) {
            return {ExplorerActionId::NavTreeActivate, treeHit.rowIndex, treeHit.nodeId};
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
        const Theme& theme,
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

        // 2. Tabs + "+" new tab + Window caption buttons (generic UiTabBar control).
        {
            UiTabBarLayout tabLayout;
            tabLayout.tabRects = r.tabRects;
            tabLayout.tabCloseRects = r.tabCloseRects;
            tabLayout.newTabRect = r.newTabRect;
            tabLayout.btnMinimize = r.btnMinimize;
            tabLayout.btnMaximize = r.btnMaximize;
            tabLayout.btnClose = r.btnClose;

            std::vector<UiTabItem> tabItems;
            tabItems.reserve(state.tabs.size());
            for (const auto& t : state.tabs) {
                tabItems.push_back({t.title, t.iconLayer, t.active});
            }

            UiTabBarVisualState tabVisual;
            tabVisual.maximized = state.maximized;
            tabVisual.hoveredTabIndex = (state.hovered.action == ExplorerActionId::TabSelect) ? state.hovered.index : -1;
            tabVisual.hoveredCloseTabIndex = (state.hovered.action == ExplorerActionId::TabClose) ? state.hovered.index : -1;
            tabVisual.newTabHovered = (state.hovered.action == ExplorerActionId::TabNew);
            tabVisual.minHovered = (state.hovered.action == ExplorerActionId::CaptionMinimize);
            tabVisual.minPressed = (state.pressed.action == ExplorerActionId::CaptionMinimize);
            tabVisual.maxHovered = (state.hovered.action == ExplorerActionId::CaptionMaximize);
            tabVisual.maxPressed = (state.pressed.action == ExplorerActionId::CaptionMaximize);
            tabVisual.closeHovered = (state.hovered.action == ExplorerActionId::CaptionClose);
            tabVisual.closePressed = (state.pressed.action == ExplorerActionId::CaptionClose);
            tabVisual.draggingTabIndex = state.draggingTabIndex;
            tabVisual.draggingTabOffsetX = state.draggingTabOffsetX;

            drawUiTabBar(mb, font, theme, s, tabLayout, tabItems, tabVisual);
        }

        // 3. Address Bar (Back, Forward, Up, Refresh, Breadcrumb Pill, Search Pill).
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
                [&](float cx, float cy, float rad, float st, ThemeColor c) { mb.drawArrowLeft(cx, cy, rad, st, c); });
        drawNavBtn(r.btnForward, ExplorerActionId::NavForward, state.canGoForward, 0xE72A,
                [&](float cx, float cy, float rad, float st, ThemeColor c) { mb.drawArrowRight(cx, cy, rad, st, c); });
        drawNavBtn(r.btnUp, ExplorerActionId::NavUp, state.canGoUp, 0xE74A,
                [&](float cx, float cy, float rad, float st, ThemeColor c) { mb.drawArrowUp(cx, cy, rad, st, c); });
        drawNavBtn(r.btnRefresh, ExplorerActionId::NavRefresh, true, 0xE72C,
                [&](float cx, float cy, float rad, float st, ThemeColor c) { mb.drawRefresh(cx, cy, rad, st, c); });

        // Breadcrumb pill (generic UiBreadcrumbBar control).
        drawUiBreadcrumbBar(
                mb, font, theme, s, r.addressPill,
                extractBreadcrumbLabels(state.breadcrumbs),
                r.breadcrumbRects,
                (state.hovered.action == ExplorerActionId::BreadcrumbClick) ? state.hovered.index : -1);

        // Live Instant Filter Search box (generic UiSearchBox control).
        if (r.searchPill.valid()) {
            UiSearchBoxView searchBox;
            searchBox.text = state.searchQuery;
            searchBox.placeholder = "Filter " + (state.activeFolderName.empty() ? "folder" : state.activeFolderName) + " (Ctrl+F)";
            searchBox.focusedHint = "Type to filter...";
            searchBox.focused = state.searchFocused;
            searchBox.caretPos = state.searchCaretPos;
            searchBox.selAnchor = state.searchSelAnchor;
            searchBox.caretVisible = state.searchCaretVisible;
            searchBox.clearHovered = (state.hovered.action == ExplorerActionId::SearchClear);
            drawUiSearchBox(mb, font, theme, s, r.searchPill, r.searchClearRect, searchBox);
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

        // 5. Left Navigation Tree (generic UiTreeView control).
        if (r.navPane.valid()) {
            const int hoveredNavRow =
                    (state.hovered.action == ExplorerActionId::NavTreeActivate ||
                     state.hovered.action == ExplorerActionId::NavTreeToggleExpand)
                    ? state.hovered.index : -1;
            drawUiTreeView(
                    mb, font, theme, s,
                    r.navPane, r.navRowHeight, state.navScrollY,
                    state.navRows, hoveredNavRow,
                    r.navScrollbar, state.navScrollbarDragging,
                    hoveredScrollbarPart(state.hovered.action,
                            ExplorerActionId::NavScrollbarUp,
                            ExplorerActionId::NavScrollbarDown,
                            ExplorerActionId::NavScrollbar));
        }

        // 6. Status Bar (generic UiStatusBar control).
        drawUiStatusBar(
                mb, font, theme, s,
                r.statusBar,
                UiStatusBarLayout{r.statusThumbMinus, r.statusThumbPlus},
                state.statusLeftText, state.statusRightText,
                state.hovered.action == ExplorerActionId::CmdThumbSmaller,
                state.hovered.action == ExplorerActionId::CmdThumbLarger);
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
