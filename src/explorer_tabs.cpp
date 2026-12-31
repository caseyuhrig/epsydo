#include "explorer_window.hpp"
#include "settings.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// =============================================================================
// Explorer tabs, navigation history, nav tree, breadcrumbs & view toggles
// =============================================================================

void ExplorerWindow::applyFolderSettings(const std::filesystem::path& dirPath) {
    const AppSettings s = SettingsStore::loadForFolder(dirPath);
    folderIndex.setSortOrder(
            s.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified,
            std::nullopt,
            s.sortAscending);
    thumbLayout.cellSize = std::clamp(s.thumbCellSize, 96, 512);
    viewSizeMode = (s.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
            : (s.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
    blackBackground = s.blackBackground;
    fullscreen = (viewSizeMode == ViewSizeMode::Fullscreen);
    if ((blackBackground || fullscreen) && activeWindow() != nullptr) {
        fullscreenMonitor = monitorForWindow(activeWindow());
    }
    slideshow.setIntervalMs(s.slideshowIntervalMs);
    slideshow.setShuffle(s.slideshowShuffle);
    hudOverlay.setPinned(s.hudPinned);
    explorerChromeVisible = s.explorerChromeVisible;
    thumbCaptionsVisible = s.thumbCaptionsVisible;
    thumbGalleryMode = s.thumbGalleryMode;
    useMoviePosters = s.useMoviePosters;
    onlineMediaArt = s.onlineMediaArt;
    thumbCache.setUseMoviePosters(useMoviePosters);
    thumbCache.setOnlineMediaArt(onlineMediaArt);
    navPaneWidthDip = std::clamp(s.navPaneWidthDip, 140, 520);
    cachedGalleryValid = false;
    thumbGridDirty = true;
    starDirty = true;
    navRowsCacheDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::updateFolderSettings(const std::function<void(AppSettings&)>& mutator) const {
    if (!mutator) return;
    SettingsStore::updateForFolder(activeFolderPath(), mutator);
}

WindowRect ExplorerWindow::defaultExplorerWindowRect(const MonitorBounds& monitor) {
    const int targetW = std::clamp(static_cast<int>(std::lround(monitor.width * 0.78)), 640, monitor.width);
    const int targetH = std::clamp(static_cast<int>(std::lround(monitor.height * 0.78)), 440, monitor.height);
    return {
        monitor.x + (monitor.width - targetW) / 2,
        monitor.y + (monitor.height - targetH) / 2,
        targetW,
        targetH
    };
}

void ExplorerWindow::ensureNavTreeLoaded() {
    if (navInitialized || shared == nullptr) return;
    shared->ensureTemplateNavTreeLoaded();
    navRoots = shared->templateNavRoots;
    navInitialized = true;
    navRowsCacheDirty = true;
}

NavTreeItem* ExplorerWindow::findNavTreeItem(std::vector<NavTreeItem>& items, const uint64_t nodeId) {
    for (NavTreeItem& item : items) {
        if (item.node.id == nodeId) return &item;
        if (NavTreeItem* found = findNavTreeItem(item.children, nodeId)) return found;
    }
    return nullptr;
}

void ExplorerWindow::flattenNavTree(
        const std::vector<NavTreeItem>& items,
        const std::filesystem::path& activeDir,
        std::vector<ExplorerNavRow>& out) {
    for (const NavTreeItem& item : items) {
        ExplorerNavRow row;
        row.nodeId = item.node.id;
        row.label = item.node.label;
        row.depth = item.depth;
        row.hasChildren = item.node.hasChildren;
        row.expanded = item.expanded;
        row.isPinned = item.node.isPinned;
        row.selected = !activeDir.empty() && !item.node.fsPath.empty() && pathsEqual(item.node.fsPath, activeDir);
        if (shared != nullptr) {
            if (const auto it = shared->navIconKeyToLayer.find(
                    !item.node.iconKey.empty() ? item.node.iconKey : ("node:" + std::to_string(item.node.id)));
                it != shared->navIconKeyToLayer.end()) {
                row.iconLayer = it->second;
            }
        }
        out.push_back(std::move(row));
        if (item.expanded && !item.children.empty()) {
            flattenNavTree(item.children, activeDir, out);
        }
    }
}

std::vector<ExplorerBreadcrumb> ExplorerWindow::buildBreadcrumbsForPath(const std::filesystem::path& dirPath) {
    std::vector<ExplorerBreadcrumb> crumbs;
    if (dirPath.empty()) return crumbs;
    std::filesystem::path acc;
    for (const std::filesystem::path& part : dirPath) {
        const std::string s = utf8FromPath(part);
        if (s.empty() || s == "\\" || s == "/") {
            acc /= part;
            continue;
        }
        acc /= part;
        std::filesystem::path target = acc;
        // Ensure Windows drive roots keep their trailing separator ("C:\") for directory validity.
        if (s.size() == 2 && s[1] == ':') {
            target = pathFromUtf8(s + "\\");
            acc = target;
        }
        crumbs.push_back({s, target});
    }
    return crumbs;
}

std::string ExplorerWindow::folderDisplayName(const std::filesystem::path& dirPath) {
    if (dirPath.empty()) return "Explorer";
    const std::filesystem::path clean = stripTrailingSeparators(dirPath);
    const std::string name = utf8FromPath(clean.filename());
    if (!name.empty()) return name;
    return utf8FromPath(clean);
}

void ExplorerWindow::syncActiveTabState(const std::filesystem::path& dir) {
    if (explorerTabs.empty()) {
        ExplorerTab t;
        t.directory = dir;
        explorerTabs.push_back(std::move(t));
        activeTabIndex = 0;
    } else if (activeTabIndex >= explorerTabs.size()) {
        activeTabIndex = explorerTabs.size() - 1;
    }
    ExplorerTab& tab = explorerTabs[activeTabIndex];
    tab.directory = dir;
    tab.favoritesOnly = thumbFavoritesOnly;
    tab.scrollY = thumbScrollY;
    if (thumbSelected < thumbFiles.size()) {
        tab.selectedPath = thumbFiles[thumbSelected];
    } else {
        tab.selectedPath.clear();
    }
}

const std::string& ExplorerWindow::cachedThumbFilenameUtf8(const size_t idx) {
    if (thumbFilenamesUtf8.size() != thumbFiles.size()) {
        thumbFilenamesUtf8.assign(thumbFiles.size(), {});
    }
    std::string& cached = thumbFilenamesUtf8[idx];
    if (cached.empty() && idx < thumbFiles.size()) {
        cached = utf8FromPath(thumbFiles[idx].filename());
    }
    return cached;
}

void ExplorerWindow::prepareExplorerStateAndRegions(const int fbWidth, const int fbHeight) {
    ensureUiResourcesInitialized();
    const float dpi = currentDpiScale();
    const std::filesystem::path curDir = activeFolderPath();
    syncActiveTabState(curDir);

    explorerState.chromeVisible = explorerChromeVisible;
    explorerState.maximized = explorerMaximized;
    explorerState.focused = explorerFocused;
    explorerState.captionsVisible = thumbCaptionsVisible;
    explorerState.galleryMode = thumbGalleryMode;
    explorerState.onlineMediaArt = onlineMediaArt;
    explorerState.useMoviePosters = useMoviePosters;
    explorerState.hasTmdbApiKey = (shared != nullptr) && shared->mediaArt.hasTmdbApiKey();
    explorerState.favoritesOnly = thumbFavoritesOnly;
    explorerState.selectedCount = thumbSelection.size();
    explorerState.canDedupe = folderIndex.isReady() && folderIndex.imageCount() >= 2;
    explorerState.hasFolderFavorites = hasFavoritesInFolder(curDir);
    explorerState.sortOrder = (folderIndex.sortOrder() == FolderSortOrder::Name) ? 1 : 0;
    explorerState.sortAscending = folderIndex.sortAscending();
    explorerState.thumbCellSize = thumbLayout.cellSize;
    explorerState.openDropdown = openDropdown;
    explorerState.filterType = thumbFilterType;
    explorerState.filterOrient = thumbFilterOrient;
    explorerState.filterColor = thumbFilterColor;
    explorerState.similarReviewActive = similarReviewActive;
    if (!explorerFocused && searchDragSelecting) {
        searchDragSelecting = false;
    }
    explorerState.searchQuery = searchInput.text;
    explorerState.searchFocused = searchFocused;
    explorerState.searchCaretPos = std::min(searchInput.caretByte, searchInput.text.size());
    explorerState.searchSelAnchor = std::min(searchInput.selAnchorByte, searchInput.text.size());
    if (searchFocused) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - searchCaretEpoch).count();
        explorerState.searchCaretVisible = ((ms / 530) % 2) == 0;
        lastSearchCaretVisible = explorerState.searchCaretVisible;
    } else {
        explorerState.searchCaretVisible = false;
    }
    explorerState.navPaneWidthDip = navPaneWidthDip;
    explorerState.navScrollY = navScrollY;
    explorerState.navScrollbarDragging = navScrollbarDragging;
    explorerState.gridScrollY = thumbScrollY;
    explorerState.gridScrollbarDragging = gridScrollbarDragging;
    explorerState.pressed = explorerPressedHit;
    explorerState.draggingTabIndex = tabDragging ? static_cast<int>(tabDragIndex) : -1;
    explorerState.draggingTabOffsetX = tabDragging ? tabDragOffsetX : 0.0f;

    const ExplorerTab& activeTab = explorerTabs[activeTabIndex];
    explorerState.canGoBack = !activeTab.backHistory.empty();
    explorerState.canGoForward = !activeTab.forwardHistory.empty();
    const std::filesystem::path parentDir = curDir.empty() ? std::filesystem::path{} : stripTrailingSeparators(curDir.parent_path());
    explorerState.canGoUp = !parentDir.empty() && !pathsEqual(parentDir, curDir);

    if (cachedBreadcrumbDir.empty() || !pathsEqual(cachedBreadcrumbDir, curDir)) {
        cachedBreadcrumbDir = curDir;
        explorerState.activeFolderName = folderDisplayName(curDir);
        explorerState.breadcrumbs = buildBreadcrumbsForPath(curDir);
    }

    // Only rebuild tab views if count, active index, or any tab directory/icon changed.
    bool tabsNeedRebuild = explorerState.tabs.size() != explorerTabs.size();
    if (!tabsNeedRebuild) {
        for (size_t i = 0; i < explorerTabs.size(); i++) {
            const int tabIconLayer = (shared != nullptr)
                    ? shared->getOrLoadFolderIconLayer(explorerTabs[i].directory)
                    : -1;
            if (explorerState.tabs[i].active != (i == activeTabIndex) ||
                explorerState.tabs[i].iconLayer != tabIconLayer ||
                explorerState.tabs[i].directory != explorerTabs[i].directory) {
                tabsNeedRebuild = true;
                break;
            }
        }
    }
    if (tabsNeedRebuild) {
        explorerState.tabs.clear();
        explorerState.tabs.reserve(explorerTabs.size());
        for (size_t i = 0; i < explorerTabs.size(); i++) {
            ExplorerTabView tv;
            tv.title = folderDisplayName(explorerTabs[i].directory);
            tv.directory = explorerTabs[i].directory;
            tv.active = (i == activeTabIndex);
            tv.iconLayer = (shared != nullptr)
                    ? shared->getOrLoadFolderIconLayer(explorerTabs[i].directory)
                    : -1;
            explorerState.tabs.push_back(std::move(tv));
        }
    }

    if (navRowsCacheDirty || cachedNavActiveDir.empty() != curDir.empty() ||
        (!curDir.empty() && !pathsEqual(cachedNavActiveDir, curDir))) {
        explorerState.navRows.clear();
        flattenNavTree(navRoots, curDir, explorerState.navRows);
        cachedNavActiveDir = curDir;
        navRowsCacheDirty = false;
    }

    // Status bar text (cache selected file size query so resize does zero disk I/O!).
    std::string leftStatus = std::to_string(thumbFiles.size()) + (thumbFiles.size() == 1 ? " item" : " items");
    if (similarReviewActive) {
        leftStatus += "  |  Similar: " + std::to_string(similarGroupCount) +
                (similarGroupCount == 1 ? " group" : " groups") + " (Esc to exit)";
    } else if (explorerState.hasActiveFilter()) {
        static constexpr const char* kColorNames[10] = {
            "", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Dark", "Light"
        };
        std::string tag;
        if (!searchInput.text.empty()) tag += "\"" + searchInput.text + "\"";
        if (thumbFilterType != ExplorerFilterType::All) {
            if (!tag.empty()) tag += ", ";
            tag += (thumbFilterType == ExplorerFilterType::Images) ? "Images"
                    : (thumbFilterType == ExplorerFilterType::Videos) ? "Videos"
                    : (thumbFilterType == ExplorerFilterType::Animated) ? "Animated" : "Folders";
        }
        if (thumbFilterOrient != ExplorerOrientationFilter::Any) {
            if (!tag.empty()) tag += ", ";
            tag += (thumbFilterOrient == ExplorerOrientationFilter::Landscape) ? "Landscape"
                    : (thumbFilterOrient == ExplorerOrientationFilter::Portrait) ? "Portrait" : "Square";
        }
        if (thumbFilterColor >= 1 && thumbFilterColor <= 9) {
            if (!tag.empty()) tag += ", ";
            tag += kColorNames[thumbFilterColor];
        }
        if (thumbFavoritesOnly) {
            if (!tag.empty()) tag += ", ";
            tag += "Favorites";
        }
        if (!tag.empty()) leftStatus += "  [Filter: " + tag + "]";
    }
    if (thumbSelection.size() > 1) {
        leftStatus += "  |  " + std::to_string(thumbSelection.size()) + " selected";
    } else if (const std::optional<size_t> selIdx = activeThumbIndex(); selIdx.has_value()) {
        const std::filesystem::path& sel = thumbFiles[*selIdx];
        leftStatus += "  |  " + cachedThumbFilenameUtf8(*selIdx);
        if (!isThumbDirectory(*selIdx)) {
            if (cachedStatusFolderGen != thumbFolderGen || cachedStatusPath != sel) {
                cachedStatusPath = sel;
                cachedStatusFolderGen = thumbFolderGen;
                cachedStatusSizeSuffix.clear();
                const platform::FileTimes ft = platform::queryFileTimes(sel);
                if (ft.valid) {
                    cachedStatusSizeSuffix = "  (" + formatBytes(ft.sizeBytes) + ")";
                }
            }
            leftStatus += cachedStatusSizeSuffix;
        }
    }
    explorerState.statusLeftText = std::move(leftStatus);
    explorerState.statusRightText = std::to_string(thumbLayout.cellSize) + "px";

    explorerRegions = computeExplorerRegions(fbWidth, fbHeight, dpi, explorerTheme, explorerState, uiFontForWindow());
    const ThumbGridMetrics gm = computeThumbMetrics(fbWidth, fbHeight);
    explorerState.gridMaxScrollY = gm.maxScrollY;
    explorerState.gridViewportH = static_cast<double>(gm.gridH);
    explorerState.gridScrollY = std::clamp(thumbScrollY, 0.0, gm.maxScrollY);
    updateExplorerGridScrollbar(explorerRegions, explorerState);
    navScrollY = std::clamp(navScrollY, 0.0f, explorerRegions.navMaxScrollY);
    explorerState.navScrollY = navScrollY;
}

void ExplorerWindow::scrollNavToThumbTop(const float desiredThumbY0) {
    const UiRect& tr = explorerRegions.navScrollbarTrack;
    const UiRect& th = explorerRegions.navScrollbarThumb;
    if (!tr.valid() || !th.valid() || explorerRegions.navMaxScrollY <= 0.0f) return;
    const float travel = std::max(1.0f, tr.height() - th.height());
    const float frac = std::clamp((desiredThumbY0 - tr.y0) / travel, 0.0f, 1.0f);
    const float next = frac * explorerRegions.navMaxScrollY;
    if (std::abs(next - navScrollY) > 0.1f) {
        navScrollY = next;
        uiDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::navigateThumbnailDirectory(
        const std::filesystem::path& dirPath,
        const std::optional<std::filesystem::path>& focusChildPath,
        const bool recordHistory,
        const std::optional<double> restoreScrollY,
        const int maxPreloadMs) {
    if (activeWindow() == nullptr) return;
    const std::filesystem::path cleanDir = resolveFullPath(stripTrailingSeparators(dirPath));
    std::error_code ec;
    if (!std::filesystem::is_directory(cleanDir, ec) || ec) {
        app_log::logWarn("Cannot navigate to missing or invalid directory: " + utf8FromPath(cleanDir) +
                (ec ? (" (" + ec.message() + ")") : ""));
        return;
    }

    const std::filesystem::path prevDir = activeFolderPath();
    if (recordHistory && !prevDir.empty() && !pathsEqual(prevDir, cleanDir) && !explorerTabs.empty()) {
        ExplorerTab& tab = explorerTabs[activeTabIndex];
        tab.backHistory.push_back(prevDir);
        tab.forwardHistory.clear();
    }

    stopSlideshow(false);
    clearAllFilters(/*refresh=*/false);
    closeDropdown();
    closeContextMenu();
    applyFolderSettings(cleanDir);
    folderIndex.setDirectory(cleanDir);
    folderWatcher.watch(cleanDir);

    ensureThumbResourcesInitialized();
    ensureUiResourcesInitialized();
    const bool wasAlreadyThumb = thumbnailMode;
    const MonitorBounds monitor = (fullscreen || blackBackground)
            ? fullscreenMonitor
            : monitorForWindow(activeWindow());
    showingEmptyMessage = false;
    fullscreen = false;
    if (viewSizeMode == ViewSizeMode::Fullscreen) {
        viewSizeMode = ViewSizeMode::Fit80;
    }
    thumbnailMode = true;
    applyBackgroundClearColors();

    syncThumbFilesFromFolderIndex(focusChildPath, 0);
    syncActiveTabState(cleanDir);

    const WindowRect targetRect = (wasAlreadyThumb && explorerChromeVisible)
            ? currentWindowRect()
            : (hasExplorerSavedRect
                    ? explorerSavedRect
                    : (explorerChromeVisible
                            ? defaultExplorerWindowRect(monitor)
                            : centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout)));
    prepareExplorerStateAndRegions(targetRect.width, targetRect.height);
    if (restoreScrollY.has_value()) {
        const ThumbGridMetrics gm = computeThumbMetrics(targetRect.width, targetRect.height);
        thumbScrollY = std::clamp(*restoreScrollY, 0.0, gm.maxScrollY);
    } else {
        thumbScrollY = 0.0;
        ensureSelectedThumbVisible(targetRect.width, targetRect.height);
    }
    // Decode & upload the visible page of icons/thumbnails behind the scenes while the
    // previous folder stays undisturbed on screen, then present atomically in a single VSync!
    if (maxPreloadMs > 0) {
        preloadVisibleThumbsBeforePresent(targetRect.width, targetRect.height, maxPreloadMs);
    } else {
        scheduleVisibleThumbnails(targetRect.width, targetRect.height);
    }
    setSceneMode(true);
    if (shown && windowHost.matchesWindowRect(activeSlot, targetRect) && !windowHost.hasClipRegion(activeSlot)) {
        // Same window rect: render in-place on the active Vulkan swapchain (zero HWND hide/show DWM flash!).
        updateSlotLayout(active(), targetRect.width, targetRect.height);
        renderSlot(active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
    } else {
        swapToStandby(targetRect, std::nullopt);
    }
    updateWindowTitle(cleanDir);
    log("Opened Explorer directory: " + utf8FromPath(activeFolderPath())
            + " (items=" + std::to_string(thumbFiles.size())
            + ", dirs=" + std::to_string(thumbDirCount) + ")");
}

void ExplorerWindow::navigateBackInTab() {
    if (!thumbnailMode || explorerTabs.empty()) {
        navigateToParentFolder();
        return;
    }
    ExplorerTab& tab = explorerTabs[activeTabIndex];
    if (!tab.backHistory.empty()) {
        const std::filesystem::path curDir = activeFolderPath();
        const std::filesystem::path target = tab.backHistory.back();
        tab.backHistory.pop_back();
        if (!curDir.empty()) tab.forwardHistory.push_back(curDir);
        navigateThumbnailDirectory(target, std::nullopt, /*recordHistory=*/false);
    } else {
        navigateToParentFolder();
    }
}

void ExplorerWindow::navigateForwardInTab() {
    if (!thumbnailMode || explorerTabs.empty()) return;
    ExplorerTab& tab = explorerTabs[activeTabIndex];
    if (tab.forwardHistory.empty()) return;
    const std::filesystem::path curDir = activeFolderPath();
    const std::filesystem::path target = tab.forwardHistory.back();
    tab.forwardHistory.pop_back();
    if (!curDir.empty()) tab.backHistory.push_back(curDir);
    navigateThumbnailDirectory(target, std::nullopt, /*recordHistory=*/false);
}

void ExplorerWindow::openNewExplorerTab(const std::filesystem::path& dirPath) {
    if (!thumbnailMode) return;
    std::filesystem::path target = dirPath.empty() ? platform::userHomeDir() : dirPath;
    std::error_code ec;
    if (!std::filesystem::is_directory(target, ec) || ec) {
        target = activeFolderPath();
    }
    if (target.empty()) return;
    syncActiveTabState(activeFolderPath());
    ExplorerTab tab;
    tab.directory = resolveFullPath(stripTrailingSeparators(target));
    explorerTabs.push_back(std::move(tab));
    activeTabIndex = explorerTabs.size() - 1;
    navigateThumbnailDirectory(explorerTabs[activeTabIndex].directory, std::nullopt, false);
}

void ExplorerWindow::openFolderInNewWindow(const std::filesystem::path& dirPath) {
    if (shared == nullptr) return;
    std::filesystem::path target = dirPath.empty() ? activeFolderPath() : dirPath;
    if (target.empty()) target = platform::userHomeDir();
    target = resolveFullPath(stripTrailingSeparators(target));
    std::error_code ec;
    if (!std::filesystem::is_directory(target, ec) || ec) return;

    PendingNewExplorerWindow req;
    req.sourceId = windowId;
    req.directory = std::move(target);
    req.monitor = (activeWindow() != nullptr) ? monitorForWindow(activeWindow()) : fullscreenMonitor;
    shared->pendingNewExplorer = std::move(req);
}

void ExplorerWindow::switchExplorerTab(const size_t idx) {
    if (!thumbnailMode || idx >= explorerTabs.size() || idx == activeTabIndex) return;
    syncActiveTabState(activeFolderPath());
    activeTabIndex = idx;
    const ExplorerTab& tab = explorerTabs[activeTabIndex];
    const std::optional<std::filesystem::path> focus = tab.selectedPath.empty()
            ? std::nullopt
            : std::optional<std::filesystem::path>(tab.selectedPath);
    navigateThumbnailDirectory(tab.directory, focus, false, tab.scrollY, /*maxPreloadMs=*/450);
}

void ExplorerWindow::closeExplorerTab(const size_t idx, const int maxPreloadMs) {
    if (!thumbnailMode || idx >= explorerTabs.size()) return;
    if (explorerTabs.size() <= 1) {
        closeRequested = true;
        return;
    }
    const bool closingActive = (idx == activeTabIndex);
    explorerTabs.erase(explorerTabs.begin() + static_cast<std::ptrdiff_t>(idx));
    if (activeTabIndex >= explorerTabs.size()) {
        activeTabIndex = explorerTabs.size() - 1;
    } else if (idx < activeTabIndex) {
        activeTabIndex--;
    }
    if (closingActive) {
        const ExplorerTab& tab = explorerTabs[activeTabIndex];
        const std::optional<std::filesystem::path> focus = tab.selectedPath.empty()
                ? std::nullopt
                : std::optional<std::filesystem::path>(tab.selectedPath);
        navigateThumbnailDirectory(tab.directory, focus, false, tab.scrollY, maxPreloadMs);
    } else {
        uiDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::cancelTabDrag() {
    if (!tabDragging) return;
    tabDragging = false;
    tabDragOffsetX = 0.0f;
    windowHost.setMouseCapture(activeSlot, false);
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::detachTabToNewWindow(const size_t idx, const float clientDropX, const float clientDropY) {
    if (!thumbnailMode || shared == nullptr || idx >= explorerTabs.size() || explorerTabs.size() <= 1) return;
    syncActiveTabState(activeFolderPath());
    const ExplorerTab& tab = explorerTabs[idx];
    if (tab.directory.empty()) return;

    int screenX = 0;
    int screenY = 0;
    if (!platform::cursorScreenPos(screenX, screenY)) {
        if (!windowHost.clientToScreen(activeSlot,
                static_cast<int>(std::lround(clientDropX)),
                static_cast<int>(std::lround(clientDropY)),
                screenX, screenY)) {
            const WindowRect cur = currentWindowRect();
            screenX = cur.x + 48;
            screenY = cur.y + 48;
        }
    }

    const WindowRect cur = currentWindowRect();
    const platform::Rect work = platform::monitorWorkAreaAtPoint(screenX, screenY);
    const int w = std::clamp(cur.width, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.width));
    const int h = std::clamp(cur.height, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.height));
    const int grabX = std::clamp(static_cast<int>(std::lround(tabDragGrabOffsetX)), 16, 180);
    const int grabY = 20;

    PendingTearOff req;
    req.sourceId = windowId;
    req.tabIndex = idx;
    req.tab = tab;
    req.rect = {screenX - grabX, screenY - grabY, w, h};
    req.grabX = grabX;
    req.grabY = grabY;
    req.thumbCellSize = thumbLayout.cellSize;
    req.navPaneWidthDip = navPaneWidthDip;
    req.chromeVisible = explorerChromeVisible;
    req.captionsVisible = thumbCaptionsVisible;
    req.galleryMode = thumbGalleryMode;
    req.useMoviePosters = useMoviePosters;
    req.onlineMediaArt = onlineMediaArt;
    req.sortOrder = folderIndex.sortOrder();
    req.sortAscending = folderIndex.sortAscending();
    shared->pendingTearOff = std::move(req);
}

void ExplorerWindow::toggleExplorerChrome() {
    if (!thumbnailMode) return;
    explorerChromeVisible = !explorerChromeVisible;
    const bool savedChrome = explorerChromeVisible;
    updateFolderSettings([savedChrome](AppSettings& s) { s.explorerChromeVisible = savedChrome; });
    const int fbW = active().viewportWidth;
    const int fbH = active().viewportHeight;
    prepareExplorerStateAndRegions(fbW, fbH);
    ensureSelectedThumbVisible(fbW, fbH);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
    if (!explorerChromeVisible) {
        showToast("Minimal Mode", "Press N to restore navigation", ModalTone::Info);
    }
}

void ExplorerWindow::toggleThumbCaptions() {
    if (!thumbnailMode) return;
    thumbCaptionsVisible = !thumbCaptionsVisible;
    const bool savedCaptions = thumbCaptionsVisible;
    updateFolderSettings([savedCaptions](AppSettings& s) { s.thumbCaptionsVisible = savedCaptions; });
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::setThumbGalleryMode(const bool enabled) {
    if (!thumbnailMode || thumbGalleryMode == enabled) return;
    thumbGalleryMode = enabled;
    cachedGalleryValid = false;
    if (thumbGalleryMode) {
        populateThumbAspectRatios(/*probeUncachedImages=*/true);
    }
    updateFolderSettings([enabled](AppSettings& s) { s.thumbGalleryMode = enabled; });
    const int fbW = active().viewportWidth;
    const int fbH = active().viewportHeight;
    prepareExplorerStateAndRegions(fbW, fbH);
    ensureSelectedThumbVisible(fbW, fbH);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::scheduleMediaArtForCurrentFolder() {
    if (shared == nullptr || !thumbnailMode) return;
    if (!onlineMediaArt) {
        shared->mediaArt.cancelWindow(windowId);
        return;
    }
    std::vector<media_art::MediaArtJobItem> items;
    items.reserve(thumbFiles.size());
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (isThumbDirectory(i) || !isSupportedVideoExtension(thumbFiles[i])) continue;
        // Skip items that already have media art loaded for this folder generation.
        if (const auto it = thumbFileToSlot.find(i); it != thumbFileToSlot.end()) {
            const ThumbGpuSlot& gs = thumbGpuSlots[it->second];
            if (gs.occupied && gs.folderGeneration == thumbFolderGen && gs.fromMediaArt) {
                continue;
            }
        }
        items.push_back({i, thumbFiles[i], false});
    }
    const MediaArtMode mode = useMoviePosters
            ? MediaArtMode::MoviePoster
            : MediaArtMode::LandscapeCard;
    shared->mediaArt.enqueueFolderItems(
            windowId,
            thumbFolderGen,
            mode,
            explorerTheme.contentBg.r,
            explorerTheme.contentBg.g,
            explorerTheme.contentBg.b,
            std::move(items));
}

void ExplorerWindow::setOnlineMediaArt(const bool enabled) {
    if (!thumbnailMode || onlineMediaArt == enabled) return;
    stopVideoPreview();
    onlineMediaArt = enabled;
    thumbCache.setOnlineMediaArt(enabled);
    updateFolderSettings([enabled](AppSettings& s) { s.onlineMediaArt = enabled; });
    if (!enabled && shared != nullptr) {
        shared->mediaArt.cancelWindow(windowId);
    }

    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (isThumbDirectory(i) || !isSupportedVideoExtension(thumbFiles[i])) continue;
        if (const auto it = thumbFileToSlot.find(i); it != thumbFileToSlot.end()) {
            const uint32_t slotIdx = it->second;
            thumbGpuSlots[slotIdx].occupied = false;
            thumbGpuSlots[slotIdx].packedQuadrant = false;
            thumbGpuSlots[slotIdx].fromMediaArt = false;
            thumbGpuSlots[slotIdx].isMoviePoster = false;
            thumbGpuSlots[slotIdx].pathKey.clear();
            thumbFileToSlot.erase(it);
        }
        thumbFailedIndices.erase(i);
        if (shared != nullptr) {
            shared->aspectRatioCache.erase(utf8FromPath(thumbFiles[i]));
        }
    }

    thumbFolderGen++;
    for (auto& gs : thumbGpuSlots) {
        if (gs.occupied) gs.folderGeneration = thumbFolderGen;
    }
    thumbAspectGen++;
    cachedGalleryValid = false;
    thumbCache.setFolder(thumbFolderGen, thumbFiles);
    scheduleMediaArtForCurrentFolder();
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::setUseMoviePosters(const bool enabled) {
    if (!thumbnailMode || useMoviePosters == enabled) return;
    stopVideoPreview();
    useMoviePosters = enabled;
    thumbCache.setUseMoviePosters(enabled);
    updateFolderSettings([enabled](AppSettings& s) { s.useMoviePosters = enabled; });

    // Evict video slots so they cleanly switch between widescreen cards and vertical
    // movie posters while keeping folders, images, PDFs, and audio resident in VRAM.
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (isThumbDirectory(i) || !isSupportedVideoExtension(thumbFiles[i])) continue;
        if (const auto it = thumbFileToSlot.find(i); it != thumbFileToSlot.end()) {
            const uint32_t slotIdx = it->second;
            thumbGpuSlots[slotIdx].occupied = false;
            thumbGpuSlots[slotIdx].packedQuadrant = false;
            thumbGpuSlots[slotIdx].fromMediaArt = false;
            thumbGpuSlots[slotIdx].isMoviePoster = false;
            thumbGpuSlots[slotIdx].pathKey.clear();
            thumbFileToSlot.erase(it);
        }
        thumbFailedIndices.erase(i);
        if (shared != nullptr) {
            shared->aspectRatioCache.erase(utf8FromPath(thumbFiles[i]));
        }
        // Keep each video's current aspect ratio until its decoded thumbnail/poster supplies the true dimensions.
    }

    thumbFolderGen++;
    for (auto& gs : thumbGpuSlots) {
        if (gs.occupied) gs.folderGeneration = thumbFolderGen;
    }
    thumbAspectGen++;
    cachedGalleryValid = false;
    thumbCache.setFolder(thumbFolderGen, thumbFiles);
    scheduleMediaArtForCurrentFolder();
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::promptTmdbApiKey() {
    if (shared == nullptr) return;
    ModalDialogConfig cfg;
    cfg.tone = ModalTone::Info;
    cfg.title = "TMDB API Key";
    cfg.message = "Optional: paste a free TMDB Developer API key (v3 key or v4 Read Access Token) from "
                  "themoviedb.org for 16:9 studio backdrops and title logos. Leave blank to use the built-in "
                  "free sources (Apple iTunes, Wikipedia, and TVmaze).";
    cfg.confirmLabel = "Save";
    cfg.cancelLabel = "Cancel";
    cfg.hasInput = true;
    cfg.initialInput = shared->mediaArt.tmdbApiKey();
    cfg.selectStemOnly = false;

    openModalDialog(std::move(cfg), nullptr,
            [this](const bool accepted, std::string key, bool) {
                if (!accepted || shared == nullptr) return;
                while (!key.empty() && std::isspace(static_cast<unsigned char>(key.front()))) key.erase(key.begin());
                while (!key.empty() && std::isspace(static_cast<unsigned char>(key.back()))) key.pop_back();

                if (!SettingsStore::saveTmdbApiKey(key)) {
                    showToast("Save Failed", "Could not save TMDB API key to settings.ini", ModalTone::Danger, 3200);
                    return;
                }
                shared->mediaArt.setTmdbApiKey(key);
                for (auto& w : shared->windows) {
                    if (w && w->thumbnailMode) {
                        w->scheduleMediaArtForCurrentFolder();
                        w->uiDirty = true;
                        w->needsRender = true;
                    }
                }
                showToast(
                        key.empty() ? "TMDB Key Cleared" : "TMDB Key Saved",
                        key.empty() ? "Using built-in free media art sources (iTunes, Wikipedia, TVmaze)"
                                    : "Fetching TMDB backdrops, logos, and posters in the background",
                        ModalTone::Positive, 2800);
            });
}

void ExplorerWindow::setThumbCellSizePreset(const int px) {
    if (!thumbnailMode) return;
    const int clamped = std::clamp(px, 96, 512);
    if (thumbLayout.cellSize == clamped) return;
    thumbLayout.cellSize = clamped;
    cachedGalleryValid = false;
    updateFolderSettings([clamped](AppSettings& s) { s.thumbCellSize = clamped; });
    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::toggleExplorerMaximize() {
    if (!thumbnailMode || activeWindow() == nullptr) return;
    if (explorerMaximized) {
        explorerMaximized = false;
        applyExplorerRoundedCorners();
        const WindowRect target = (explorerRestoreRect.width >= 200 && explorerRestoreRect.height >= 200)
                ? explorerRestoreRect
                : defaultExplorerWindowRect(monitorForWindow(activeWindow()));
        swapToStandby(target, std::nullopt);
    } else {
        explorerRestoreRect = currentWindowRect();
        explorerMaximized = true;
        applyExplorerRoundedCorners();
        const platform::Rect work = windowHost.monitorWorkAreaForSlot(activeSlot);
        const WindowRect target{work.x, work.y, work.width, work.height};
        swapToStandby(target, std::nullopt);
    }
}

void ExplorerWindow::refreshCurrentFolder() {
    const std::filesystem::path dir = activeFolderPath();
    if (dir.empty()) return;
    const std::filesystem::path prevFocus = focusedThumbPath();
    // Invalidate cached GPU slots for the current folder so manual Refresh reloads changed files.
    for (const auto& [idx, slotIdx] : thumbFileToSlot) {
        thumbGpuSlots[slotIdx].occupied = false;
        thumbGpuSlots[slotIdx].packedQuadrant = false;
        thumbGpuSlots[slotIdx].pathKey.clear();
    }
    thumbFileToSlot.clear();
    thumbFailedIndices.clear();
    if (folderIndex.directory().empty()) {
        folderIndex.setDirectory(dir);
    } else {
        folderIndex.refresh(std::nullopt);
    }
    if (thumbnailMode) {
        ensureThumbResourcesInitialized();
    }
    reloadFavoritesIfChanged();
    folderWatcher.clearPending();
    const std::optional<std::filesystem::path> focusOpt =
            prevFocus.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevFocus);
    syncThumbFilesFromFolderIndex(focusOpt, thumbSelected);
    // Always bump generation and re-register with thumbCache even when the file list is unchanged
    // so cleared GPU slots are re-decoded cleanly and scheduleVisibleThumbnails() never early-returns.
    thumbFolderGen++;
    for (auto& gs : thumbGpuSlots) {
        if (gs.occupied) gs.folderGeneration = thumbFolderGen;
    }
    thumbCache.setFolder(thumbFolderGen, thumbFiles);
    scheduleMediaArtForCurrentFolder();
    populateThumbAspectRatios(/*probeUncachedImages=*/thumbGalleryMode);
    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::navigateToParentFolder() {
    if (transferInProgress) return;
    const std::filesystem::path curDir = activeFolderPath();
    if (curDir.empty()) {
        log("Navigate to parent skipped: active folder is empty");
        return;
    }
    const std::filesystem::path parent = stripTrailingSeparators(curDir.parent_path());
    if (parent.empty() || pathsEqual(parent, curDir)) {
        log("Navigate to parent skipped: already at root (" + utf8FromPath(curDir) + ")");
        return;
    }
    log("Navigate to parent: " + utf8FromPath(curDir) + " -> " + utf8FromPath(parent));
    navigateThumbnailDirectory(parent, curDir, true);
}

void ExplorerWindow::enterThumbnailMode() {
    if (thumbnailMode || showingEmptyMessage || activeWindow() == nullptr) return;
    if (!folderIndex.isReady()) {
        showToast("Indexing Folder", "Please wait while files are scanned.", ModalTone::Warning);
        return;
    }
    stopSlideshow(false);
    ensureThumbResourcesInitialized();
    ensureUiResourcesInitialized();

    const MonitorBounds monitor = (fullscreen || blackBackground)
            ? fullscreenMonitor
            : monitorForWindow(activeWindow());
    fullscreen = false;
    if (viewSizeMode == ViewSizeMode::Fullscreen) {
        viewSizeMode = ViewSizeMode::Fit80;
    }
    thumbnailMode = true;
    panningImage = false;
    applyBackgroundClearColors();

    const std::optional<std::filesystem::path> focus =
            currentFilePath.empty() ? std::nullopt : std::optional<std::filesystem::path>(currentFilePath);
    syncThumbFilesFromFolderIndex(focus, thumbDirCount + folderIndex.currentIndex());

    const WindowRect targetRect = hasExplorerSavedRect
            ? explorerSavedRect
            : (explorerChromeVisible
                    ? defaultExplorerWindowRect(monitor)
                    : centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout));
    prepareExplorerStateAndRegions(targetRect.width, targetRect.height);
    thumbScrollY = 0.0;
    ensureSelectedThumbVisible(targetRect.width, targetRect.height);
    preloadVisibleThumbsBeforePresent(targetRect.width, targetRect.height, 90);
    setSceneMode(true);
    swapToStandby(targetRect, std::nullopt);
    log("Entered Explorer/Thumbnail mode: " + utf8FromPath(activeFolderPath())
            + " (items=" + std::to_string(thumbFiles.size())
            + ", dirs=" + std::to_string(thumbDirCount) + ")");
}

void ExplorerWindow::exitThumbnailModeAndOpenSelected(
        const bool toggledByKey,
        const std::optional<ViewSizeMode> initialViewSizeMode,
        const bool startSlideshow) {
    if (!thumbnailMode) return;
    stopVideoPreview();
    if (thumbSelected < thumbFiles.size() && isThumbDirectory(thumbSelected)) {
        if (!toggledByKey || !hasLoadedImage) {
            navigateThumbnailDirectory(thumbFiles[thumbSelected], std::nullopt, true);
            return;
        }
        // Pressed T while hovering a folder tile -> return to previously open image cleanly.
        if (!explorerMaximized) {
            explorerSavedRect = currentWindowRect();
            hasExplorerSavedRect = (explorerSavedRect.width >= 200 && explorerSavedRect.height >= 200);
        }
        thumbCache.clearPending();
        if (shared != nullptr) shared->mediaArt.cancelWindow(windowId);
        thumbnailMode = false;
        setSceneMode(false);
        applyBackgroundClearColors();
        const MonitorBounds monitor = monitorForWindow(activeWindow());
        if (blackBackground) {
            fullscreenMonitor = monitor;
            const WindowRect monRect{
                    monitor.x, monitor.y,
                    monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
            swapToStandby(monRect, std::nullopt);
            return;
        }
        const int contentW = imageWidth > 0 ? imageWidth : DEFAULT_WINDOW_WIDTH;
        const int contentH = imageHeight > 0 ? imageHeight : DEFAULT_WINDOW_HEIGHT;
        const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect rect = windowRectForImage(contentW, contentH, monitor, nonFsMode);
        swapToStandby(rect, std::nullopt);
        return;
    }
    // Non-directory files: resolve Windows .lnk shortcuts to folders/images directly inside epsydo,
    // and open other files/apps/virtual shortcuts in their default Windows application.
    std::filesystem::path imageToOpen;
    if (!toggledByKey && thumbSelected >= thumbDirCount && thumbSelected < thumbFiles.size()) {
        const std::filesystem::path chosen = thumbFiles[thumbSelected];
        if (FolderIndex::isSupportedImageExtension(chosen)) {
            imageToOpen = chosen;
        } else if (initialViewSizeMode.has_value() || startSlideshow) {
            // Image presentation commands (Fullscreen, Actual Size, Slideshow) must never invoke the OS shell launcher.
            return;
        } else {
            const platform::ShellShortcutInfo lnk = platform::resolveShellShortcut(chosen);
            if (lnk.isShortcut) {
                if (!lnk.hasArguments && lnk.targetExists && lnk.targetIsDirectory) {
                    navigateThumbnailDirectory(lnk.targetPath, std::nullopt, true);
                    return;
                }
                if (!lnk.hasArguments && lnk.targetExists && !lnk.targetIsDirectory &&
                    FolderIndex::isSupportedImageExtension(lnk.targetPath)) {
                    imageToOpen = lnk.targetPath;
                } else if (lnk.hasTargetPath && !lnk.targetExists) {
                    showToast("Broken Shortcut", "Target not found: " + utf8FromPath(lnk.targetPath),
                            ModalTone::Warning, 3000);
                    return;
                } else {
                    stopVideoPreview();
                    if (!platform::openFileWithDefaultApp(chosen)) {
                        showToast("Open Failed", "Could not open " + utf8FromPath(chosen.filename()),
                                ModalTone::Danger, 2800);
                    }
                    return;
                }
            } else {
                stopVideoPreview();
                if (!platform::openFileWithDefaultApp(chosen)) {
                    showToast("Open Failed", "Could not open " + utf8FromPath(chosen.filename()),
                            ModalTone::Danger, 2800);
                }
                return;
            }
        }
    }
    // Double-clicking (or pressing Enter on) an image opens it in its own borderless Image View
    // window while keeping the Explorer folder view open underneath!
    if (!toggledByKey && shared != nullptr && !imageToOpen.empty()) {
        PendingOpenImage req;
        req.sourceId = windowId;
        req.imagePath = imageToOpen;
        req.monitor = (activeWindow() != nullptr) ? monitorForWindow(activeWindow()) : fullscreenMonitor;
        req.sortOrder = folderIndex.sortOrder();
        req.sortAscending = folderIndex.sortAscending();
        req.thumbCellSize = thumbLayout.cellSize;
        req.navPaneWidthDip = navPaneWidthDip;
        req.chromeVisible = explorerChromeVisible;
        req.captionsVisible = thumbCaptionsVisible;
        req.galleryMode = thumbGalleryMode;
        req.useMoviePosters = useMoviePosters;
        req.onlineMediaArt = onlineMediaArt;
        req.initialViewSizeMode = initialViewSizeMode;
        req.startSlideshow = startSlideshow;
        shared->pendingOpenImage = std::move(req);
        return;
    }
    if (!explorerMaximized) {
        explorerSavedRect = currentWindowRect();
        hasExplorerSavedRect = (explorerSavedRect.width >= 200 && explorerSavedRect.height >= 200);
    }
    if (blackBackground) {
        fullscreenMonitor = monitorForWindow(activeWindow());
    }
    if (thumbSelected >= thumbDirCount && thumbSelected < thumbFiles.size() &&
        FolderIndex::isSupportedImageExtension(thumbFiles[thumbSelected])) {
        const std::filesystem::path chosen = thumbFiles[thumbSelected];
        selectFolderIndexByPath(chosen);
        if (loadImage(chosen, true, false)) return;
    }
    // Fallback if no images exist in folder or selected failed to decode.
    if (!hasLoadedImage) return;
    thumbCache.clearPending();
    if (shared != nullptr) shared->mediaArt.cancelWindow(windowId);
    thumbnailMode = false;
    setSceneMode(false);
    applyBackgroundClearColors();
    const MonitorBounds monitor = blackBackground ? fullscreenMonitor : monitorForWindow(activeWindow());
    if (blackBackground) {
        const WindowRect monRect{
                monitor.x, monitor.y,
                monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
        swapToStandby(monRect, std::nullopt);
        return;
    }
    const int contentW = (hasLoadedImage && imageWidth > 0) ? imageWidth : DEFAULT_WINDOW_WIDTH;
    const int contentH = (hasLoadedImage && imageHeight > 0) ? imageHeight : DEFAULT_WINDOW_HEIGHT;
    const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
            ? ViewSizeMode::Actual
            : ViewSizeMode::Fit80;
    const WindowRect rect = windowRectForImage(contentW, contentH, monitor, nonFsMode);
    swapToStandby(rect, std::nullopt);
}

void ExplorerWindow::openDirectoryInThumbnails(const std::filesystem::path& dirPath) {
    const std::filesystem::path cleanDir = stripTrailingSeparators(dirPath);
    FolderIndex probe;
    probe.setSortOrder(folderIndex.sortOrder(), std::nullopt, folderIndex.sortAscending());
    probe.setDirectory(cleanDir);
    if (probe.allDirectories().empty() && probe.allFiles().empty() && probe.allOtherFiles().empty()) {
        showUserMessage("No supported files or folders found in: " + utf8FromPath(cleanDir), true);
        return;
    }
    navigateThumbnailDirectory(cleanDir);
}
