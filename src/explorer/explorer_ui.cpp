#include "explorer/explorer_ui.hpp"

#include <algorithm>
#include <cmath>

namespace {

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

std::vector<UiToolbarButtonSpec> buildCommandToolbarSpecs(const ExplorerUiState& state) {
    std::vector<UiToolbarButtonSpec> specs;
    auto addBtn = [&](const ExplorerActionId act, const std::string& label, const uint32_t icon,
                      const bool active, const bool enabled, const bool hasChevron = false,
                      const bool alignRight = false) {
        specs.push_back({static_cast<int>(act), label, icon, active, enabled, hasChevron, alignRight, false});
    };
    auto addSep = [&]() {
        UiToolbarButtonSpec sep;
        sep.isSeparator = true;
        specs.push_back(sep);
    };

    addBtn(ExplorerActionId::CmdNewFolder, "New", 0xE710, false, true);
    addSep();
    addBtn(ExplorerActionId::CmdRename, "Rename", 0xE8AC, false, state.selectedCount == 1);
    addBtn(ExplorerActionId::CmdDelete, "Delete", 0xE74D, false, state.selectedCount > 0);
    addSep();
    addBtn(ExplorerActionId::CmdSortMenu, "Sort", 0xE8CB,
            state.openDropdown == ExplorerDropdownKind::Sort, true, true);
    addBtn(ExplorerActionId::CmdViewMenu, "View", state.galleryMode ? 0xF0E2 : 0xE80A,
            state.openDropdown == ExplorerDropdownKind::View, true, true);
    addBtn(ExplorerActionId::CmdFilterMenu, "Filter", 0xE71C,
            state.openDropdown == ExplorerDropdownKind::Filter ||
            state.filterType != ExplorerFilterType::All ||
            state.filterOrient != ExplorerOrientationFilter::Any ||
            state.filterColor != 0,
            true, true);
    addBtn(ExplorerActionId::CmdToolsMenu, "Tools", 0xE90F,
            state.openDropdown == ExplorerDropdownKind::Tools || state.similarReviewActive, true, true);
    addBtn(ExplorerActionId::CmdToggleChrome, "Minimal (N)", 0, false, true, false, true);
    return specs;
}

std::vector<UiDropdownItem> buildDropdownItems(const ExplorerUiState& state) {
    std::vector<UiDropdownItem> items;
    auto pushItem = [&](const ExplorerMenuAction act, const std::string& label,
                        const std::string& shortcut, const bool checked,
                        const bool radio, const bool enabled = true) {
        items.push_back({static_cast<int>(act), label, shortcut, {}, false, false, checked, radio, enabled});
    };
    auto pushSep = [&]() {
        items.push_back({static_cast<int>(ExplorerMenuAction::None), {}, {}, {}, true, false, false, false, false});
    };
    auto pushColorRow = [&]() {
        items.push_back({static_cast<int>(ExplorerMenuAction::None), "Dominant color", {}, {}, false, true, false, false, true});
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
    return items;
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
    if (fw >= dip(420.0f, r.dpiScale)) {
        r.navPane = {b, bodyTop, b + navW, bodyBottom};
        const float splitHalf = dip(3.0f, r.dpiScale);
        r.navSplitter = {r.navPane.x1 - splitHalf, bodyTop, r.navPane.x1 + splitHalf, bodyBottom};
        r.gridRect = {r.navPane.x1 + 1.0f, bodyTop, fw - b, bodyBottom};
    } else {
        r.gridRect = {b, bodyTop, fw - b, bodyBottom};
    }

    // Title bar tabs + "+" button + window caption buttons.
    const UiTabBarLayout tabLayout = computeUiTabBarLayout(r.titleBar, r.dpiScale, state.tabs);
    r.tabRects = tabLayout.tabRects;
    r.tabCloseRects = tabLayout.tabCloseRects;
    r.newTabRect = tabLayout.newTabRect;
    r.btnMinimize = tabLayout.btnMinimize;
    r.btnMaximize = tabLayout.btnMaximize;
    r.btnClose = tabLayout.btnClose;

    // Address bar: Back, Forward, Up, Refresh + Breadcrumb Pill + Search Pill.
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
    r.breadcrumbRects = computeUiBreadcrumbRects(
            r.addressPill, r.dpiScale, state.breadcrumbs, font);

    // Command bar toolbar & active dropdown menu.
    r.commandToolbar = computeUiToolbarLayout(r.commandBar, r.dpiScale, font, buildCommandToolbarSpecs(state));
    if (state.openDropdown != ExplorerDropdownKind::None) {
        ExplorerActionId anchorAct = ExplorerActionId::None;
        if (state.openDropdown == ExplorerDropdownKind::Sort) anchorAct = ExplorerActionId::CmdSortMenu;
        else if (state.openDropdown == ExplorerDropdownKind::View) anchorAct = ExplorerActionId::CmdViewMenu;
        else if (state.openDropdown == ExplorerDropdownKind::Filter) anchorAct = ExplorerActionId::CmdFilterMenu;
        else if (state.openDropdown == ExplorerDropdownKind::Tools) anchorAct = ExplorerActionId::CmdToolsMenu;

        UiRect anchorRect{};
        for (const auto& btn : r.commandToolbar.buttons) {
            if (btn.actionId == static_cast<int>(anchorAct)) {
                anchorRect = btn.rect;
                break;
            }
        }
        if (anchorRect.valid()) {
            const float minW = (state.openDropdown == ExplorerDropdownKind::Filter) ? 256.0f : 196.0f;
            r.dropdown = computeUiDropdownLayout(
                    anchorRect, fbWidth, fbHeight, r.dpiScale, font, buildDropdownItems(state), minW, 10);
        }
    }

    // Navigation pane scroll metrics.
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

    // Main thumbnail grid scrollbar metrics.
    updateExplorerGridScrollbar(r, state);

    // Status bar trailing zoom controls.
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
    if (state.openDropdown != ExplorerDropdownKind::None && r.dropdown.rect.valid()) {
        const UiDropdownHit ddHit = hitTestUiDropdown(r.dropdown, px, py);
        if (ddHit.kind == UiDropdownHit::Kind::ColorSwatch) {
            return {ExplorerActionId::DropdownColorSwatch, ddHit.index, 0};
        }
        if (ddHit.kind == UiDropdownHit::Kind::Item) {
            return {ExplorerActionId::DropdownItem, ddHit.index, 0};
        }
        if (ddHit.kind == UiDropdownHit::Kind::Backdrop) {
            return {ExplorerActionId::DropdownBackdrop, -1, 0};
        }
        // Allow hovering/clicking toolbar dropdown triggers to switch or toggle menus.
        if (const int btnIdx = hitTestUiToolbar(r.commandToolbar, px, py); btnIdx >= 0) {
            const auto act = static_cast<ExplorerActionId>(r.commandToolbar.buttons[static_cast<size_t>(btnIdx)].actionId);
            if (act == ExplorerActionId::CmdSortMenu || act == ExplorerActionId::CmdViewMenu ||
                act == ExplorerActionId::CmdFilterMenu || act == ExplorerActionId::CmdToolsMenu) {
                return {act, btnIdx, 0};
            }
        }
        return {ExplorerActionId::DropdownDismiss, -1, 0};
    }

    // Caption buttons & tabs.
    if (r.btnClose.contains(px, py)) return {ExplorerActionId::CaptionClose, -1, 0};
    if (r.btnMaximize.contains(px, py)) return {ExplorerActionId::CaptionMaximize, -1, 0};
    if (r.btnMinimize.contains(px, py)) return {ExplorerActionId::CaptionMinimize, -1, 0};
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
    if (const int btnIdx = hitTestUiToolbar(r.commandToolbar, px, py); btnIdx >= 0) {
        return {static_cast<ExplorerActionId>(r.commandToolbar.buttons[static_cast<size_t>(btnIdx)].actionId),
                btnIdx, 0};
    }

    // Splitter & scrollbars.
    if (r.navSplitter.valid() && r.navSplitter.contains(px, py)) {
        return {ExplorerActionId::NavSplitter, -1, 0};
    }
    if (const ExplorerActionId sbAct = mapScrollbarHit(
                r.navScrollbar.hitTest(px, py),
                ExplorerActionId::NavScrollbarUp,
                ExplorerActionId::NavScrollbarDown,
                ExplorerActionId::NavScrollbar);
        sbAct != ExplorerActionId::None) {
        return {sbAct, -1, 0};
    }
    if (const ExplorerActionId sbAct = mapScrollbarHit(
                r.gridScrollbar.hitTest(px, py),
                ExplorerActionId::GridScrollbarUp,
                ExplorerActionId::GridScrollbarDown,
                ExplorerActionId::GridScrollbar);
        sbAct != ExplorerActionId::None) {
        return {sbAct, -1, 0};
    }

    // Navigation tree rows.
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

    // Status bar & grid area.
    if (r.statusThumbMinus.contains(px, py)) return {ExplorerActionId::CmdThumbSmaller, -1, 0};
    if (r.statusThumbPlus.contains(px, py)) return {ExplorerActionId::CmdThumbLarger, -1, 0};
    if (r.gridRect.contains(px, py)) return {ExplorerActionId::GridArea, -1, 0};
    return {};
}

platform::ChromeHit hitTestExplorerWindowChrome(
        const ExplorerRegions& r,
        const ExplorerUiState& state,
        const float px, const float py) {
    const platform::ChromeHit edgeHit = hitTestUiWindowResizeBorder(
            r.fbWidth, r.fbHeight, r.dpiScale, state.maximized, px, py);
    if (edgeHit != platform::ChromeHit::Client) {
        return edgeHit;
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

    if (state.chromeVisible) {
        // 1. Background bands & 1px dividers (gridRect stays transparent for the GPU thumbnail grid).
        mb.rect(r.titleBar, theme.titleBarBg);
        mb.rect(r.addressBar, theme.activeTabBg);
        mb.rect(r.commandBar, theme.commandBarBg);
        if (r.navPane.valid()) {
            mb.rect(r.navPane, theme.navPaneBg);
        }
        mb.rect(r.statusBar, theme.statusBarBg);

        mb.rect(r.addressBar.x0, r.addressBar.y1, r.addressBar.x1, r.addressBar.y1 + 1.0f, theme.separator);
        mb.rect(r.commandBar.x0, r.commandBar.y1, r.commandBar.x1, r.commandBar.y1 + 1.0f, theme.separator);
        if (r.navPane.valid()) {
            mb.rect(r.navPane.x1, r.navPane.y0, r.navPane.x1 + 1.0f, r.navPane.y1, theme.subtleDivider);
        }

        // 2. Title bar (tabs, "+", and window caption buttons).
        {
            UiTabBarLayout tabLayout;
            tabLayout.tabRects = r.tabRects;
            tabLayout.tabCloseRects = r.tabCloseRects;
            tabLayout.newTabRect = r.newTabRect;
            tabLayout.btnMinimize = r.btnMinimize;
            tabLayout.btnMaximize = r.btnMaximize;
            tabLayout.btnClose = r.btnClose;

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

            drawUiTabBar(mb, font, theme, s, tabLayout, state.tabs, tabVisual);
        }

        // 3. Address bar (nav buttons, breadcrumb pill, search box).
        drawUiIconButton(mb, font, theme, s, r.btnBack, state.canGoBack,
                state.hovered.action == ExplorerActionId::NavBack, 0xE72B, UiFallbackIcon::ArrowLeft);
        drawUiIconButton(mb, font, theme, s, r.btnForward, state.canGoForward,
                state.hovered.action == ExplorerActionId::NavForward, 0xE72A, UiFallbackIcon::ArrowRight);
        drawUiIconButton(mb, font, theme, s, r.btnUp, state.canGoUp,
                state.hovered.action == ExplorerActionId::NavUp, 0xE74A, UiFallbackIcon::ArrowUp);
        drawUiIconButton(mb, font, theme, s, r.btnRefresh, true,
                state.hovered.action == ExplorerActionId::NavRefresh, 0xE72C, UiFallbackIcon::Refresh);

        drawUiBreadcrumbBar(
                mb, font, theme, s, r.addressPill,
                state.breadcrumbs,
                r.breadcrumbRects,
                (state.hovered.action == ExplorerActionId::BreadcrumbClick) ? state.hovered.index : -1);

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

        // 4. Command bar toolbar.
        int hoveredCmdIdx = -1;
        if (state.hovered.index >= 0 &&
            static_cast<size_t>(state.hovered.index) < r.commandToolbar.buttons.size() &&
            r.commandToolbar.buttons[static_cast<size_t>(state.hovered.index)].actionId ==
                    static_cast<int>(state.hovered.action)) {
            hoveredCmdIdx = state.hovered.index;
        }
        drawUiToolbar(mb, font, theme, s, r.commandBar, r.commandToolbar, hoveredCmdIdx);

        // 5. Left navigation tree.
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

        // 6. Status bar.
        drawUiStatusBar(
                mb, font, theme, s,
                r.statusBar,
                UiStatusBarLayout{r.statusThumbMinus, r.statusThumbPlus},
                state.statusLeftText, state.statusRightText,
                state.hovered.action == ExplorerActionId::CmdThumbSmaller,
                state.hovered.action == ExplorerActionId::CmdThumbLarger);
    }

    // 7. Grid scrollbar & thumbnail tile overlays (drawn in both Explorer and Minimal modes).
    r.gridScrollbar.draw(mb, font, theme, s, state.gridScrollbarDragging,
            hoveredScrollbarPart(state.hovered.action,
                    ExplorerActionId::GridScrollbarUp,
                    ExplorerActionId::GridScrollbarDown,
                    ExplorerActionId::GridScrollbar));

    drawExplorerTileOverlays(
            mb, font, theme, s, r.gridRect, state.thumbCellSize,
            state.captionsVisible, state.selectedCount,
            state.visibleCaptions, state.visibleTvOverlays, state.visibleSelectedTiles);

    // 8. Active toolbar dropdown popup menu (floats above grid & tile overlays).
    if (state.chromeVisible && state.openDropdown != ExplorerDropdownKind::None && r.dropdown.rect.valid()) {
        UiDropdownHit ddHov;
        if (state.hovered.action == ExplorerActionId::DropdownItem) {
            ddHov = {UiDropdownHit::Kind::Item, state.hovered.index};
        } else if (state.hovered.action == ExplorerActionId::DropdownColorSwatch) {
            ddHov = {UiDropdownHit::Kind::ColorSwatch, state.hovered.index};
        }
        drawUiDropdownMenu(mb, font, theme, s, r.dropdown, state.filterColor, ddHov);
    }

    // 9. Custom 1px rounded outer window border.
    drawUiWindowBorder(mb, theme, r.fbWidth, r.fbHeight, s, r.borderPx, state.focused);
}
