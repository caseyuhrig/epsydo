#include "explorer/explorer_ui.hpp"

#include <algorithm>
#include <cmath>

namespace {

std::vector<UiToolbarButtonSpec> buildCommandToolbarSpecs(const ExplorerUiState& state) {
    std::vector<UiToolbarButtonSpec> specs;
    auto addBtn = [&](const ExplorerActionId act, const std::string& label, const UiIcon icon,
                      const bool active, const bool enabled, const bool hasChevron = false,
                      const bool alignRight = false) {
        specs.push_back({static_cast<int>(act), label, icon, active, enabled, hasChevron, alignRight, false});
    };
    auto addSep = [&]() {
        UiToolbarButtonSpec sep;
        sep.isSeparator = true;
        specs.push_back(sep);
    };

    addBtn(ExplorerActionId::CmdNewFolder, "New", UiIcon::Add, false, true);
    addSep();
    addBtn(ExplorerActionId::CmdRename, "Rename", UiIcon::Rename, false, state.selectedCount == 1);
    addBtn(ExplorerActionId::CmdDelete, "Delete", UiIcon::Delete, false, state.selectedCount > 0);
    addSep();
    addBtn(ExplorerActionId::CmdSortMenu, "Sort", UiIcon::Sort,
            state.openDropdown == ExplorerDropdownKind::Sort, true, true);
    addBtn(ExplorerActionId::CmdViewMenu, "View", state.galleryMode ? UiIcon::ViewGallery : UiIcon::ViewGrid,
            state.openDropdown == ExplorerDropdownKind::View, true, true);
    addBtn(ExplorerActionId::CmdFilterMenu, "Filter", UiIcon::Filter,
            state.openDropdown == ExplorerDropdownKind::Filter ||
            state.filterType != ExplorerFilterType::All ||
            state.filterOrient != ExplorerOrientationFilter::Any ||
            state.filterColor != 0,
            true, true);
    addBtn(ExplorerActionId::CmdToolsMenu, "Tools", UiIcon::Tools,
            state.openDropdown == ExplorerDropdownKind::Tools || state.similarReviewActive, true, true);
    addBtn(ExplorerActionId::CmdToggleChrome, "Minimal (N)", UiIcon::None, false, true, false, true);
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

void ExplorerLayout::computeExplicit(const LayoutContext& ctx) {
    ExplorerRegions& r = regions_;
    const ExplorerUiState& state = state_;
    ExplorerControls& c = controls_;
    r = {};
    r.controls = &c;
    c.gridScrollbar.clear();

    if (ctx.theme == nullptr || ctx.font == nullptr) return;
    const Theme& theme = *ctx.theme;
    UiFontAtlas& font = *ctx.font;

    const int fbWidth = static_cast<int>(std::lround(ctx.bounds.width()));
    const int fbHeight = static_cast<int>(std::lround(ctx.bounds.height()));
    r.fbWidth = fbWidth;
    r.fbHeight = fbHeight;
    r.dpiScale = std::clamp(ctx.dpiScale, 1.0f, 3.0f);
    r.borderPx = state.maximized ? 0 : std::max(1, static_cast<int>(std::lround(theme.borderThicknessDip * r.dpiScale)));

    const float b = static_cast<float>(r.borderPx);
    const float fw = static_cast<float>(fbWidth);
    const float fh = static_cast<float>(fbHeight);

    auto makeSubCtx = [&](const UiRect& rect) {
        LayoutContext sub;
        sub.bounds = rect;
        sub.dpiScale = r.dpiScale;
        sub.theme = &theme;
        sub.font = &font;
        return sub;
    };

    if (!state.chromeVisible) {
        c.tabBar.setVisible(false);
        c.tabBar.layout(makeSubCtx({}));
        c.breadcrumbBar.setVisible(false);
        c.breadcrumbBar.layout(makeSubCtx({}));
        c.searchBox.setVisible(false);
        c.searchBox.layout(makeSubCtx({}));
        c.commandToolbar.setVisible(false);
        c.commandToolbar.layout(makeSubCtx({}));
        c.bodySplit.setVisible(false);
        c.bodySplit.layout(makeSubCtx({}));
        c.statusBar.setVisible(false);
        c.statusBar.layout(makeSubCtx({}));

        r.gridRect = {b, b, std::max(b, fw - b), std::max(b, fh - b)};
        c.gridScrollbar.compute(r.gridRect, r.dpiScale, state.gridScrollY, state.gridMaxScrollY, state.gridViewportH);
        return;
    }

    c.tabBar.setVisible(true);
    c.breadcrumbBar.setVisible(true);
    c.commandToolbar.setVisible(true);
    c.bodySplit.setVisible(true);
    c.statusBar.setVisible(true);

    const float titleH = dip(38.0f, r.dpiScale);
    const float addrH = dip(44.0f, r.dpiScale);
    const float cmdH = dip(40.0f, r.dpiScale);
    const float statusH = dip(26.0f, r.dpiScale);

    const UiRect titleBarRect{b, b, fw - b, b + titleH};
    r.addressBar = {b, titleBarRect.y1, fw - b, titleBarRect.y1 + addrH};
    const UiRect commandBarRect{b, r.addressBar.y1 + 1.0f, fw - b, r.addressBar.y1 + 1.0f + cmdH};
    const UiRect statusBarRect{b, std::max(commandBarRect.y1 + 1.0f, fh - b - statusH), fw - b, fh - b};

    const float bodyTop = commandBarRect.y1 + 1.0f;
    const float bodyBottom = std::max(bodyTop, statusBarRect.y0);
    const UiRect bodyRect{b, bodyTop, fw - b, bodyBottom};

    // Title bar control (tabs + "+" + window caption buttons).
    c.tabBar.model = &state.tabs;
    c.tabBar.layout(makeSubCtx(titleBarRect));

    // Address bar: nav buttons + UiBreadcrumbBar + UiSearchBox.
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
    c.searchBox.setVisible(showSearch);
    c.searchBox.view.text = state.searchQuery;
    if (showSearch) {
        const UiRect searchRect{
            r.addressBar.x1 - pillPad - searchW, addrCy - pillH * 0.5f,
            r.addressBar.x1 - pillPad, addrCy + pillH * 0.5f
        };
        c.searchBox.layout(makeSubCtx(searchRect));
    } else {
        c.searchBox.layout(makeSubCtx({}));
    }

    const float addrPillRight = showSearch ? (c.searchBox.bounds().x0 - dip(8.0f, r.dpiScale)) : (r.addressBar.x1 - pillPad);
    const UiRect crumbRect{
        ax + dip(6.0f, r.dpiScale), addrCy - pillH * 0.5f,
        std::max(ax + dip(60.0f, r.dpiScale), addrPillRight), addrCy + pillH * 0.5f
    };
    c.breadcrumbBar.model = &state.breadcrumbs;
    c.breadcrumbBar.layout(makeSubCtx(crumbRect));

    // Command bar toolbar & active dropdown menu.
    c.commandToolbar.specs = buildCommandToolbarSpecs(state);
    c.commandToolbar.layout(makeSubCtx(commandBarRect));
    if (state.openDropdown != ExplorerDropdownKind::None) {
        ExplorerActionId anchorAct = ExplorerActionId::None;
        if (state.openDropdown == ExplorerDropdownKind::Sort) anchorAct = ExplorerActionId::CmdSortMenu;
        else if (state.openDropdown == ExplorerDropdownKind::View) anchorAct = ExplorerActionId::CmdViewMenu;
        else if (state.openDropdown == ExplorerDropdownKind::Filter) anchorAct = ExplorerActionId::CmdFilterMenu;
        else if (state.openDropdown == ExplorerDropdownKind::Tools) anchorAct = ExplorerActionId::CmdToolsMenu;

        const UiRect anchorRect = c.commandToolbar.buttonRectForAction(static_cast<int>(anchorAct));
        if (anchorRect.valid()) {
            const float minW = (state.openDropdown == ExplorerDropdownKind::Filter) ? 256.0f : 196.0f;
            r.dropdown = computeUiDropdownLayout(
                    anchorRect, fbWidth, fbHeight, r.dpiScale, font, buildDropdownItems(state), minW, 10);
        }
    }

    // Body split pane (UiTreeView | splitter | gridArea).
    c.bodySplit.splitLayout().splitPosDip = static_cast<float>(state.navPaneWidthDip);
    c.bodySplit.splitLayout().minFirstDip = 140.0f;
    c.bodySplit.splitLayout().maxFirstFraction = 0.45f;
    c.bodySplit.splitLayout().collapseBelowDip = 420.0f;
    c.navTree->rows = &state.navRows;
    c.navTree->scrollY = state.navScrollY;
    c.bodySplit.layout(makeSubCtx(bodyRect));
    r.gridRect = c.gridArea->bounds();

    // Main thumbnail grid scrollbar.
    c.gridScrollbar.compute(r.gridRect, r.dpiScale, state.gridScrollY, state.gridMaxScrollY, state.gridViewportH);

    // Status bar.
    c.statusBar.layout(makeSubCtx(statusBarRect));
}

ExplorerHitResult hitTestExplorerUi(
        const ExplorerRegions& r,
        const ExplorerUiState& state,
        const float px, const float py) {
    const ExplorerControls* c = r.controls;
    if (c == nullptr) return {};

    if (!state.chromeVisible) {
        if (const UiScrollbarPart part = c->gridScrollbar.hitTestPart(px, py); part != UiScrollbarPart::None) {
            return {ExplorerActionId::GridScrollbar, -1, 0, part};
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
        if (const int btnIdx = c->commandToolbar.hitTestButton(px, py); btnIdx >= 0) {
            const auto act = static_cast<ExplorerActionId>(c->commandToolbar.buttons[static_cast<size_t>(btnIdx)].actionId);
            if (act == ExplorerActionId::CmdSortMenu || act == ExplorerActionId::CmdViewMenu ||
                act == ExplorerActionId::CmdFilterMenu || act == ExplorerActionId::CmdToolsMenu) {
                return {act, btnIdx, 0};
            }
        }
        return {ExplorerActionId::DropdownDismiss, -1, 0};
    }

    // Title bar (caption buttons, tabs, "+", drag strip).
    if (const UiTabBarHit tabHit = c->tabBar.hitTestPart(px, py); tabHit.kind != UiTabBarHit::Kind::None) {
        switch (tabHit.kind) {
            case UiTabBarHit::Kind::Close: return {ExplorerActionId::CaptionClose, -1, 0};
            case UiTabBarHit::Kind::Maximize: return {ExplorerActionId::CaptionMaximize, -1, 0};
            case UiTabBarHit::Kind::Minimize: return {ExplorerActionId::CaptionMinimize, -1, 0};
            case UiTabBarHit::Kind::TabClose: return {ExplorerActionId::TabClose, tabHit.tabIndex, 0};
            case UiTabBarHit::Kind::Tab: return {ExplorerActionId::TabSelect, tabHit.tabIndex, 0};
            case UiTabBarHit::Kind::NewTab: return {ExplorerActionId::TabNew, -1, 0};
            case UiTabBarHit::Kind::DragArea: return {ExplorerActionId::CaptionDrag, -1, 0};
            case UiTabBarHit::Kind::None: break;
        }
    }

    // Address bar.
    if (r.btnBack.contains(px, py)) return {ExplorerActionId::NavBack, -1, 0};
    if (r.btnForward.contains(px, py)) return {ExplorerActionId::NavForward, -1, 0};
    if (r.btnUp.contains(px, py)) return {ExplorerActionId::NavUp, -1, 0};
    if (r.btnRefresh.contains(px, py)) return {ExplorerActionId::NavRefresh, -1, 0};
    if (const int crumbIdx = c->breadcrumbBar.hitTestSegment(px, py); crumbIdx >= 0) {
        return {ExplorerActionId::BreadcrumbClick, crumbIdx, 0};
    }
    if (const UiSearchBoxPart sbPart = c->searchBox.hitTestPart(px, py); sbPart != UiSearchBoxPart::None) {
        return {sbPart == UiSearchBoxPart::Clear ? ExplorerActionId::SearchClear : ExplorerActionId::SearchBoxClick, -1, 0};
    }

    // Command bar.
    if (const int btnIdx = c->commandToolbar.hitTestButton(px, py); btnIdx >= 0) {
        return {static_cast<ExplorerActionId>(c->commandToolbar.buttons[static_cast<size_t>(btnIdx)].actionId),
                btnIdx, 0};
    }

    // Split pane divider takes priority at navTree/grid boundary.
    if (c->bodySplit.hitTestSplitter(px, py)) {
        return {ExplorerActionId::NavSplitter, -1, 0};
    }

    // Main thumbnail grid scrollbar.
    if (const UiScrollbarPart part = c->gridScrollbar.hitTestPart(px, py); part != UiScrollbarPart::None) {
        return {ExplorerActionId::GridScrollbar, -1, 0, part};
    }

    // Navigation tree (scrollbar + rows).
    if (const UiTreeHit treeHit = c->navTree->hitTestPart(px, py); treeHit.kind != UiTreeHit::Kind::None) {
        if (treeHit.kind == UiTreeHit::Kind::Scrollbar) {
            return {ExplorerActionId::NavScrollbar, -1, 0, treeHit.scrollbarPart};
        }
        if (treeHit.kind == UiTreeHit::Kind::ToggleExpand) {
            return {ExplorerActionId::NavTreeToggleExpand, treeHit.rowIndex, treeHit.nodeId};
        }
        if (treeHit.kind == UiTreeHit::Kind::Activate) {
            return {ExplorerActionId::NavTreeActivate, treeHit.rowIndex, treeHit.nodeId};
        }
    }

    // Status bar & grid area.
    if (const UiStatusBarPart sbPart = c->statusBar.hitTestPart(px, py); sbPart != UiStatusBarPart::None) {
        return {sbPart == UiStatusBarPart::Minus ? ExplorerActionId::CmdThumbSmaller : ExplorerActionId::CmdThumbLarger, -1, 0};
    }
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
    ExplorerControls* c = r.controls;
    if (r.fbWidth <= 0 || r.fbHeight <= 0 || c == nullptr) return;
    outVertices.reserve(2048);
    outIndices.reserve(3072);

    UiMeshBuilder mb(r.fbWidth, r.fbHeight, outVertices, outIndices);
    const float s = r.dpiScale;
    const UiRenderContext rctx{font, theme, s};

    if (state.chromeVisible) {
        // 1. Background bands & 1px dividers (gridRect stays transparent for the GPU thumbnail grid).
        mb.rect(c->tabBar.bounds(), theme.titleBarBg);
        mb.rect(r.addressBar, theme.activeTabBg);
        mb.rect(c->commandToolbar.bounds(), theme.commandBarBg);
        if (c->navTree->bounds().valid()) {
            mb.rect(c->navTree->bounds(), theme.navPaneBg);
        }
        mb.rect(c->statusBar.bounds(), theme.statusBarBg);

        mb.rect(r.addressBar.x0, r.addressBar.y1, r.addressBar.x1, r.addressBar.y1 + 1.0f, theme.separator);
        mb.rect(c->commandToolbar.bounds().x0, c->commandToolbar.bounds().y1,
                c->commandToolbar.bounds().x1, c->commandToolbar.bounds().y1 + 1.0f, theme.separator);

        // 2. Title bar (UiTabBar).
        c->tabBar.model = &state.tabs;
        c->tabBar.visual = {};
        c->tabBar.visual.maximized = state.maximized;
        c->tabBar.visual.hoveredTabIndex = (state.hovered.action == ExplorerActionId::TabSelect) ? state.hovered.index : -1;
        c->tabBar.visual.hoveredCloseTabIndex = (state.hovered.action == ExplorerActionId::TabClose) ? state.hovered.index : -1;
        c->tabBar.visual.newTabHovered = (state.hovered.action == ExplorerActionId::TabNew);
        c->tabBar.visual.minHovered = (state.hovered.action == ExplorerActionId::CaptionMinimize);
        c->tabBar.visual.minPressed = (state.pressed.action == ExplorerActionId::CaptionMinimize);
        c->tabBar.visual.maxHovered = (state.hovered.action == ExplorerActionId::CaptionMaximize);
        c->tabBar.visual.maxPressed = (state.pressed.action == ExplorerActionId::CaptionMaximize);
        c->tabBar.visual.closeHovered = (state.hovered.action == ExplorerActionId::CaptionClose);
        c->tabBar.visual.closePressed = (state.pressed.action == ExplorerActionId::CaptionClose);
        c->tabBar.visual.draggingTabIndex = state.draggingTabIndex;
        c->tabBar.visual.draggingTabOffsetX = state.draggingTabOffsetX;
        c->tabBar.render(mb, rctx);

        // 3. Address bar (nav buttons, UiBreadcrumbBar, UiSearchBox).
        drawUiIconButton(mb, font, theme, s, r.btnBack, state.canGoBack,
                state.hovered.action == ExplorerActionId::NavBack, UiIcon::ArrowLeft);
        drawUiIconButton(mb, font, theme, s, r.btnForward, state.canGoForward,
                state.hovered.action == ExplorerActionId::NavForward, UiIcon::ArrowRight);
        drawUiIconButton(mb, font, theme, s, r.btnUp, state.canGoUp,
                state.hovered.action == ExplorerActionId::NavUp, UiIcon::ArrowUp);
        drawUiIconButton(mb, font, theme, s, r.btnRefresh, true,
                state.hovered.action == ExplorerActionId::NavRefresh, UiIcon::Refresh);

        c->breadcrumbBar.model = &state.breadcrumbs;
        c->breadcrumbBar.hoveredSegmentIndex =
                (state.hovered.action == ExplorerActionId::BreadcrumbClick) ? state.hovered.index : -1;
        c->breadcrumbBar.render(mb, rctx);

        c->searchBox.view.text = state.searchQuery;
        c->searchBox.view.placeholder = "Filter " + (state.activeFolderName.empty() ? "folder" : state.activeFolderName) + " (Ctrl+F)";
        c->searchBox.view.focusedHint = "Type to filter...";
        c->searchBox.view.focused = state.searchFocused;
        c->searchBox.view.caretPos = state.searchCaretPos;
        c->searchBox.view.selAnchor = state.searchSelAnchor;
        c->searchBox.view.caretVisible = state.searchCaretVisible;
        c->searchBox.view.clearHovered = (state.hovered.action == ExplorerActionId::SearchClear);
        c->searchBox.render(mb, rctx);

        // 4. Command bar (UiToolbar).
        c->commandToolbar.hoveredIndex = -1;
        if (state.hovered.index >= 0 &&
            static_cast<size_t>(state.hovered.index) < c->commandToolbar.buttons.size() &&
            c->commandToolbar.buttons[static_cast<size_t>(state.hovered.index)].actionId ==
                    static_cast<int>(state.hovered.action)) {
            c->commandToolbar.hoveredIndex = state.hovered.index;
        }
        c->commandToolbar.render(mb, rctx);

        // 5. Split pane (1px divider + UiTreeView + its owned UiScrollbar).
        c->navTree->rows = &state.navRows;
        c->navTree->scrollY = state.navScrollY;
        c->navTree->hoveredRowIndex =
                (state.hovered.action == ExplorerActionId::NavTreeActivate ||
                 state.hovered.action == ExplorerActionId::NavTreeToggleExpand)
                ? state.hovered.index : -1;
        c->navTree->scrollbar.dragging = state.navScrollbarDragging;
        c->navTree->scrollbar.hoveredPart = (state.hovered.action == ExplorerActionId::NavScrollbar)
                ? state.hovered.scrollbarPart : UiScrollbarPart::None;
        c->bodySplit.render(mb, rctx);

        // 6. Status bar (UiStatusBar).
        c->statusBar.leftText = state.statusLeftText;
        c->statusBar.rightText = state.statusRightText;
        c->statusBar.minusHovered = (state.hovered.action == ExplorerActionId::CmdThumbSmaller);
        c->statusBar.plusHovered = (state.hovered.action == ExplorerActionId::CmdThumbLarger);
        c->statusBar.render(mb, rctx);
    }

    // 7. Grid scrollbar & thumbnail tile overlays (drawn in both Explorer and Minimal modes).
    c->gridScrollbar.dragging = state.gridScrollbarDragging;
    c->gridScrollbar.hoveredPart = (state.hovered.action == ExplorerActionId::GridScrollbar)
            ? state.hovered.scrollbarPart : UiScrollbarPart::None;
    c->gridScrollbar.render(mb, rctx);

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
