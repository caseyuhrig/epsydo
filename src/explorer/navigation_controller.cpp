#include "explorer/navigation_controller.hpp"
#include "explorer/explorer_window.hpp"
#include "core/settings.hpp"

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

void NavigationController::applyFolderSettings(const std::filesystem::path& dirPath) {
    const AppSettings s = SettingsStore::loadForFolder(dirPath);
    win_.folderIndex.setSortOrder(
            s.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified,
            std::nullopt,
            s.sortAscending);
    win_.thumbLayout.cellSize = std::clamp(s.thumbCellSize, 96, 512);
    win_.viewSizeMode = (s.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
            : (s.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
    win_.blackBackground = s.blackBackground;
    win_.fullscreen = (win_.viewSizeMode == ViewSizeMode::Fullscreen);
    if ((win_.blackBackground || win_.fullscreen) && win_.activeWindow() != nullptr) {
        win_.fullscreenMonitor = monitorForWindow(win_.activeWindow());
    }
    win_.slideshow.setIntervalMs(s.slideshowIntervalMs);
    win_.slideshow.setShuffle(s.slideshowShuffle);
    win_.hudOverlay.setPinned(s.hudPinned);
    win_.explorerChromeVisible = s.explorerChromeVisible;
    win_.thumbCaptionsVisible = s.thumbCaptionsVisible;
    win_.thumbGalleryMode = s.thumbGalleryMode;
    win_.useMoviePosters = s.useMoviePosters;
    win_.onlineMediaArt = s.onlineMediaArt;
    win_.thumbCache.setUseMoviePosters(win_.useMoviePosters);
    win_.thumbCache.setOnlineMediaArt(win_.onlineMediaArt);
    win_.navPaneWidthDip = std::clamp(s.navPaneWidthDip, 140, 520);
    win_.cachedGalleryValid = false;
    win_.thumbGridDirty = true;
    win_.starDirty = true;
    win_.navRowsCacheDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void NavigationController::updateFolderSettings(const std::function<void(AppSettings&)>& mutator) const {
    if (!mutator) return;
    SettingsStore::updateForFolder(win_.activeFolderPath(), mutator);
}

WindowRect NavigationController::defaultExplorerWindowRect(const MonitorBounds& monitor) {
    const int targetW = std::clamp(static_cast<int>(std::lround(monitor.width * 0.78)), 640, monitor.width);
    const int targetH = std::clamp(static_cast<int>(std::lround(monitor.height * 0.78)), 440, monitor.height);
    return {
        monitor.x + (monitor.width - targetW) / 2,
        monitor.y + (monitor.height - targetH) / 2,
        targetW,
        targetH
    };
}

void NavigationController::ensureNavTreeLoaded() {
    if (win_.navInitialized || win_.shared == nullptr) return;
    win_.shared->ensureTemplateNavTreeLoaded();
    win_.navRoots = win_.shared->templateNavRoots;
    win_.navInitialized = true;
    win_.navRowsCacheDirty = true;
}

NavTreeItem* NavigationController::findNavTreeItem(std::vector<NavTreeItem>& items, const uint64_t nodeId) {
    for (NavTreeItem& item : items) {
        if (item.node.id == nodeId) return &item;
        if (NavTreeItem* found = findNavTreeItem(item.children, nodeId)) return found;
    }
    return nullptr;
}

void NavigationController::flattenNavTree(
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
        if (win_.shared != nullptr) {
            if (const auto it = win_.shared->navIconKeyToLayer.find(
                    !item.node.iconKey.empty() ? item.node.iconKey : ("node:" + std::to_string(item.node.id)));
                it != win_.shared->navIconKeyToLayer.end()) {
                row.iconLayer = it->second;
            }
        }
        out.push_back(std::move(row));
        if (item.expanded && !item.children.empty()) {
            flattenNavTree(item.children, activeDir, out);
        }
    }
}

std::vector<ExplorerBreadcrumb> NavigationController::buildBreadcrumbsForPath(const std::filesystem::path& dirPath) {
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

std::string NavigationController::folderDisplayName(const std::filesystem::path& dirPath) {
    if (dirPath.empty()) return "Explorer";
    const std::filesystem::path clean = stripTrailingSeparators(dirPath);
    const std::string name = utf8FromPath(clean.filename());
    if (!name.empty()) return name;
    return utf8FromPath(clean);
}

void NavigationController::syncActiveTabState(const std::filesystem::path& dir) {
    if (win_.explorerTabs.empty()) {
        ExplorerTab t;
        t.directory = dir;
        win_.explorerTabs.push_back(std::move(t));
        win_.activeTabIndex = 0;
    } else if (win_.activeTabIndex >= win_.explorerTabs.size()) {
        win_.activeTabIndex = win_.explorerTabs.size() - 1;
    }
    ExplorerTab& tab = win_.explorerTabs[win_.activeTabIndex];
    tab.directory = dir;
    tab.favoritesOnly = win_.filters.favoritesOnly;
    tab.scrollY = win_.thumbScrollY;
    if (win_.thumbSelected < win_.thumbFiles.size()) {
        tab.selectedPath = win_.thumbFiles[win_.thumbSelected];
    } else {
        tab.selectedPath.clear();
    }
}

const std::string& NavigationController::cachedThumbFilenameUtf8(const size_t idx) {
    if (win_.thumbFilenamesUtf8.size() != win_.thumbFiles.size()) {
        win_.thumbFilenamesUtf8.assign(win_.thumbFiles.size(), {});
    }
    std::string& cached = win_.thumbFilenamesUtf8[idx];
    if (cached.empty() && idx < win_.thumbFiles.size()) {
        cached = utf8FromPath(win_.thumbFiles[idx].filename());
    }
    return cached;
}

void NavigationController::prepareExplorerStateAndRegions(const int fbWidth, const int fbHeight) {
    win_.renderer.ensureUiResourcesInitialized();
    const float dpi = win_.currentDpiScale();
    const std::filesystem::path curDir = win_.activeFolderPath();
    syncActiveTabState(curDir);

    win_.explorerState.chromeVisible = win_.explorerChromeVisible;
    win_.explorerState.maximized = win_.explorerMaximized;
    win_.explorerState.focused = win_.explorerFocused;
    win_.explorerState.captionsVisible = win_.thumbCaptionsVisible;
    win_.explorerState.galleryMode = win_.thumbGalleryMode;
    win_.explorerState.onlineMediaArt = win_.onlineMediaArt;
    win_.explorerState.useMoviePosters = win_.useMoviePosters;
    win_.explorerState.hasTmdbApiKey = (win_.shared != nullptr) && win_.shared->mediaArt.hasTmdbApiKey();
    win_.explorerState.favoritesOnly = win_.filters.favoritesOnly;
    win_.explorerState.selectedCount = win_.thumbSelection.size();
    win_.explorerState.canDedupe = win_.folderIndex.isReady() && win_.folderIndex.imageCount() >= 2;
    win_.explorerState.hasFolderFavorites = win_.favorites.hasInFolder(curDir);
    win_.explorerState.sortOrder = (win_.folderIndex.sortOrder() == FolderSortOrder::Name) ? 1 : 0;
    win_.explorerState.sortAscending = win_.folderIndex.sortAscending();
    win_.explorerState.thumbCellSize = win_.thumbLayout.cellSize;
    win_.explorerState.openDropdown = win_.modals.openDropdown();
    win_.explorerState.filterType = win_.filters.filterType;
    win_.explorerState.filterOrient = win_.filters.filterOrient;
    win_.explorerState.filterColor = win_.filters.filterColor;
    win_.explorerState.similarReviewActive = win_.filters.similarReviewActive;
    if (!win_.explorerFocused && win_.filters.searchDragSelecting) {
        win_.filters.searchDragSelecting = false;
    }
    win_.explorerState.searchQuery = win_.filters.searchInput.text;
    win_.explorerState.searchFocused = win_.filters.searchFocused;
    win_.explorerState.searchCaretPos = std::min(win_.filters.searchInput.caretByte, win_.filters.searchInput.text.size());
    win_.explorerState.searchSelAnchor = std::min(win_.filters.searchInput.selAnchorByte, win_.filters.searchInput.text.size());
    if (win_.filters.searchFocused) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - win_.filters.searchCaretEpoch).count();
        win_.explorerState.searchCaretVisible = ((ms / 530) % 2) == 0;
        win_.filters.lastSearchCaretVisible = win_.explorerState.searchCaretVisible;
    } else {
        win_.explorerState.searchCaretVisible = false;
    }
    win_.explorerState.navPaneWidthDip = win_.navPaneWidthDip;
    win_.explorerState.navScrollY = win_.navScrollY;
    win_.explorerState.navScrollbarDragging = win_.navScrollbarDragging;
    win_.explorerState.gridScrollY = win_.thumbScrollY;
    win_.explorerState.gridScrollbarDragging = win_.gridScrollbarDragging;
    win_.explorerState.pressed = win_.explorerPressedHit;
    win_.explorerState.draggingTabIndex = win_.tabDragging ? static_cast<int>(win_.tabDragIndex) : -1;
    win_.explorerState.draggingTabOffsetX = win_.tabDragging ? win_.tabDragOffsetX : 0.0f;

    const ExplorerTab& activeTab = win_.explorerTabs[win_.activeTabIndex];
    win_.explorerState.canGoBack = !activeTab.backHistory.empty();
    win_.explorerState.canGoForward = !activeTab.forwardHistory.empty();
    const std::filesystem::path parentDir = curDir.empty() ? std::filesystem::path{} : stripTrailingSeparators(curDir.parent_path());
    win_.explorerState.canGoUp = !parentDir.empty() && !pathsEqual(parentDir, curDir);

    if (win_.cachedBreadcrumbDir.empty() || !pathsEqual(win_.cachedBreadcrumbDir, curDir)) {
        win_.cachedBreadcrumbDir = curDir;
        win_.explorerState.activeFolderName = folderDisplayName(curDir);
        win_.explorerState.breadcrumbs = buildBreadcrumbsForPath(curDir);
    }

    // Only rebuild tab views if count, active index, or any tab directory/icon changed.
    bool tabsNeedRebuild = win_.explorerState.tabs.size() != win_.explorerTabs.size();
    if (!tabsNeedRebuild) {
        for (size_t i = 0; i < win_.explorerTabs.size(); i++) {
            const int tabIconLayer = (win_.shared != nullptr)
                    ? win_.shared->getOrLoadFolderIconLayer(win_.explorerTabs[i].directory)
                    : -1;
            if (win_.explorerState.tabs[i].active != (i == win_.activeTabIndex) ||
                win_.explorerState.tabs[i].iconLayer != tabIconLayer ||
                win_.explorerState.tabs[i].directory != win_.explorerTabs[i].directory) {
                tabsNeedRebuild = true;
                break;
            }
        }
    }
    if (tabsNeedRebuild) {
        win_.explorerState.tabs.clear();
        win_.explorerState.tabs.reserve(win_.explorerTabs.size());
        for (size_t i = 0; i < win_.explorerTabs.size(); i++) {
            ExplorerTabView tv;
            tv.title = folderDisplayName(win_.explorerTabs[i].directory);
            tv.directory = win_.explorerTabs[i].directory;
            tv.active = (i == win_.activeTabIndex);
            tv.iconLayer = (win_.shared != nullptr)
                    ? win_.shared->getOrLoadFolderIconLayer(win_.explorerTabs[i].directory)
                    : -1;
            win_.explorerState.tabs.push_back(std::move(tv));
        }
    }

    if (win_.navRowsCacheDirty || win_.cachedNavActiveDir.empty() != curDir.empty() ||
        (!curDir.empty() && !pathsEqual(win_.cachedNavActiveDir, curDir))) {
        win_.explorerState.navRows.clear();
        flattenNavTree(win_.navRoots, curDir, win_.explorerState.navRows);
        win_.cachedNavActiveDir = curDir;
        win_.navRowsCacheDirty = false;
    }

    // Status bar text (cache selected file size query so resize does zero disk I/O!).
    std::string leftStatus = std::to_string(win_.thumbFiles.size()) + (win_.thumbFiles.size() == 1 ? " item" : " items");
    if (win_.filters.similarReviewActive) {
        leftStatus += "  |  Similar: " + std::to_string(win_.filters.similarGroupCount) +
                (win_.filters.similarGroupCount == 1 ? " group" : " groups") + " (Esc to exit)";
    } else if (win_.explorerState.hasActiveFilter()) {
        static constexpr const char* kColorNames[10] = {
            "", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Dark", "Light"
        };
        std::string tag;
        if (!win_.filters.searchInput.text.empty()) tag += "\"" + win_.filters.searchInput.text + "\"";
        if (win_.filters.filterType != ExplorerFilterType::All) {
            if (!tag.empty()) tag += ", ";
            tag += (win_.filters.filterType == ExplorerFilterType::Images) ? "Images"
                    : (win_.filters.filterType == ExplorerFilterType::Videos) ? "Videos"
                    : (win_.filters.filterType == ExplorerFilterType::Animated) ? "Animated" : "Folders";
        }
        if (win_.filters.filterOrient != ExplorerOrientationFilter::Any) {
            if (!tag.empty()) tag += ", ";
            tag += (win_.filters.filterOrient == ExplorerOrientationFilter::Landscape) ? "Landscape"
                    : (win_.filters.filterOrient == ExplorerOrientationFilter::Portrait) ? "Portrait" : "Square";
        }
        if (win_.filters.filterColor >= 1 && win_.filters.filterColor <= 9) {
            if (!tag.empty()) tag += ", ";
            tag += kColorNames[win_.filters.filterColor];
        }
        if (win_.filters.favoritesOnly) {
            if (!tag.empty()) tag += ", ";
            tag += "Favorites";
        }
        if (!tag.empty()) leftStatus += "  [Filter: " + tag + "]";
    }
    if (win_.thumbSelection.size() > 1) {
        leftStatus += "  |  " + std::to_string(win_.thumbSelection.size()) + " selected";
    } else if (const std::optional<size_t> selIdx = win_.thumbGrid.activeIndex(); selIdx.has_value()) {
        const std::filesystem::path& sel = win_.thumbFiles[*selIdx];
        leftStatus += "  |  " + cachedThumbFilenameUtf8(*selIdx);
        if (!win_.isThumbDirectory(*selIdx)) {
            if (win_.cachedStatusFolderGen != win_.thumbFolderGen || win_.cachedStatusPath != sel) {
                win_.cachedStatusPath = sel;
                win_.cachedStatusFolderGen = win_.thumbFolderGen;
                win_.cachedStatusSizeSuffix.clear();
                const platform::FileTimes ft = platform::queryFileTimes(sel);
                if (ft.valid) {
                    win_.cachedStatusSizeSuffix = "  (" + formatBytes(ft.sizeBytes) + ")";
                }
            }
            leftStatus += win_.cachedStatusSizeSuffix;
        }
    }
    win_.explorerState.statusLeftText = std::move(leftStatus);
    win_.explorerState.statusRightText = std::to_string(win_.thumbLayout.cellSize) + "px";

    win_.explorerRegions = computeExplorerRegions(fbWidth, fbHeight, dpi, win_.explorerTheme, win_.explorerState, win_.uiFontForWindow());
    const ThumbGridMetrics gm = win_.thumbGrid.computeMetrics(fbWidth, fbHeight);
    win_.explorerState.gridMaxScrollY = gm.maxScrollY;
    win_.explorerState.gridViewportH = static_cast<double>(gm.gridH);
    win_.explorerState.gridScrollY = std::clamp(win_.thumbScrollY, 0.0, gm.maxScrollY);
    updateExplorerGridScrollbar(win_.explorerRegions, win_.explorerState);
    win_.navScrollY = std::clamp(win_.navScrollY, 0.0f, win_.explorerRegions.navMaxScrollY);
    win_.explorerState.navScrollY = win_.navScrollY;
}

void NavigationController::scrollNavToThumbTop(const float desiredThumbY0) {
    const UiRect& tr = win_.explorerRegions.navScrollbarTrack;
    const UiRect& th = win_.explorerRegions.navScrollbarThumb;
    if (!tr.valid() || !th.valid() || win_.explorerRegions.navMaxScrollY <= 0.0f) return;
    const float travel = std::max(1.0f, tr.height() - th.height());
    const float frac = std::clamp((desiredThumbY0 - tr.y0) / travel, 0.0f, 1.0f);
    const float next = frac * win_.explorerRegions.navMaxScrollY;
    if (std::abs(next - win_.navScrollY) > 0.1f) {
        win_.navScrollY = next;
        win_.uiDirty = true;
        win_.needsRender = true;
    }
}

void NavigationController::navigateDirectory(
        const std::filesystem::path& dirPath,
        const std::optional<std::filesystem::path>& focusChildPath,
        const bool recordHistory,
        const std::optional<double> restoreScrollY,
        const int maxPreloadMs) {
    if (win_.activeWindow() == nullptr) return;
    const std::filesystem::path cleanDir = resolveFullPath(stripTrailingSeparators(dirPath));
    std::error_code ec;
    if (!std::filesystem::is_directory(cleanDir, ec) || ec) {
        app_log::logWarn("Cannot navigate to missing or invalid directory: " + utf8FromPath(cleanDir) +
                (ec ? (" (" + ec.message() + ")") : ""));
        return;
    }

    const std::filesystem::path prevDir = win_.activeFolderPath();
    if (recordHistory && !prevDir.empty() && !pathsEqual(prevDir, cleanDir) && !win_.explorerTabs.empty()) {
        ExplorerTab& tab = win_.explorerTabs[win_.activeTabIndex];
        tab.backHistory.push_back(prevDir);
        tab.forwardHistory.clear();
    }

    win_.imageView.stopSlideshow(false);
    win_.filters.clearAll(/*refresh=*/false);
    win_.modals.closeDropdown();
    win_.modals.closeContextMenu();
    applyFolderSettings(cleanDir);
    win_.folderIndex.setDirectory(cleanDir);
    win_.folderWatcher.watch(cleanDir);

    win_.thumbGrid.ensureResourcesInitialized();
    win_.renderer.ensureUiResourcesInitialized();
    const bool wasAlreadyThumb = win_.thumbnailMode;
    const MonitorBounds monitor = (win_.fullscreen || win_.blackBackground)
            ? win_.fullscreenMonitor
            : monitorForWindow(win_.activeWindow());
    win_.showingEmptyMessage = false;
    win_.fullscreen = false;
    if (win_.viewSizeMode == ViewSizeMode::Fullscreen) {
        win_.viewSizeMode = ViewSizeMode::Fit80;
    }
    win_.thumbnailMode = true;
    win_.renderer.applyBackgroundClearColors();

    win_.filters.syncThumbFilesFromFolderIndex(focusChildPath, 0);
    syncActiveTabState(cleanDir);

    const WindowRect targetRect = (wasAlreadyThumb && win_.explorerChromeVisible)
            ? win_.currentWindowRect()
            : (win_.hasExplorerSavedRect
                    ? win_.explorerSavedRect
                    : (win_.explorerChromeVisible
                            ? defaultExplorerWindowRect(monitor)
                            : centeredThumbWindowRect(win_.thumbFiles.size(), monitor, win_.thumbLayout)));
    prepareExplorerStateAndRegions(targetRect.width, targetRect.height);
    if (restoreScrollY.has_value()) {
        const ThumbGridMetrics gm = win_.thumbGrid.computeMetrics(targetRect.width, targetRect.height);
        win_.thumbScrollY = std::clamp(*restoreScrollY, 0.0, gm.maxScrollY);
    } else {
        win_.thumbScrollY = 0.0;
        win_.thumbGrid.ensureSelectedVisible(targetRect.width, targetRect.height);
    }
    // Decode & upload the visible page of icons/thumbnails behind the scenes while the
    // previous folder stays undisturbed on screen, then present atomically in a single VSync!
    if (maxPreloadMs > 0) {
        win_.thumbGrid.preloadVisibleBeforePresent(targetRect.width, targetRect.height, maxPreloadMs);
    } else {
        win_.thumbGrid.scheduleVisible(targetRect.width, targetRect.height);
    }
    win_.renderer.setSceneMode(true);
    if (win_.shown && win_.windowHost.matchesWindowRect(win_.activeSlot, targetRect) && !win_.windowHost.hasClipRegion(win_.activeSlot)) {
        // Same window rect: render in-place on the active Vulkan swapchain (zero HWND hide/show DWM flash!).
        win_.renderer.updateSlotLayout(win_.active(), targetRect.width, targetRect.height);
        win_.renderer.renderSlot(win_.active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
    } else {
        win_.renderer.swapToStandby(targetRect, std::nullopt);
    }
    win_.updateWindowTitle(cleanDir);
    log("Opened Explorer directory: " + utf8FromPath(win_.activeFolderPath())
            + " (items=" + std::to_string(win_.thumbFiles.size())
            + ", dirs=" + std::to_string(win_.thumbDirCount) + ")");
}

void NavigationController::navigateBackInTab() {
    if (!win_.thumbnailMode || win_.explorerTabs.empty()) {
        navigateToParentFolder();
        return;
    }
    ExplorerTab& tab = win_.explorerTabs[win_.activeTabIndex];
    if (!tab.backHistory.empty()) {
        const std::filesystem::path curDir = win_.activeFolderPath();
        const std::filesystem::path target = tab.backHistory.back();
        tab.backHistory.pop_back();
        if (!curDir.empty()) tab.forwardHistory.push_back(curDir);
        navigateDirectory(target, std::nullopt, /*recordHistory=*/false);
    } else {
        navigateToParentFolder();
    }
}

void NavigationController::navigateForwardInTab() {
    if (!win_.thumbnailMode || win_.explorerTabs.empty()) return;
    ExplorerTab& tab = win_.explorerTabs[win_.activeTabIndex];
    if (tab.forwardHistory.empty()) return;
    const std::filesystem::path curDir = win_.activeFolderPath();
    const std::filesystem::path target = tab.forwardHistory.back();
    tab.forwardHistory.pop_back();
    if (!curDir.empty()) tab.backHistory.push_back(curDir);
    navigateDirectory(target, std::nullopt, /*recordHistory=*/false);
}

void NavigationController::openNewTab(const std::filesystem::path& dirPath) {
    if (!win_.thumbnailMode) return;
    std::filesystem::path target = dirPath.empty() ? platform::userHomeDir() : dirPath;
    std::error_code ec;
    if (!std::filesystem::is_directory(target, ec) || ec) {
        target = win_.activeFolderPath();
    }
    if (target.empty()) return;
    syncActiveTabState(win_.activeFolderPath());
    ExplorerTab tab;
    tab.directory = resolveFullPath(stripTrailingSeparators(target));
    win_.explorerTabs.push_back(std::move(tab));
    win_.activeTabIndex = win_.explorerTabs.size() - 1;
    navigateDirectory(win_.explorerTabs[win_.activeTabIndex].directory, std::nullopt, false);
}

void NavigationController::openFolderInNewWindow(const std::filesystem::path& dirPath) {
    if (win_.shared == nullptr) return;
    std::filesystem::path target = dirPath.empty() ? win_.activeFolderPath() : dirPath;
    if (target.empty()) target = platform::userHomeDir();
    target = resolveFullPath(stripTrailingSeparators(target));
    std::error_code ec;
    if (!std::filesystem::is_directory(target, ec) || ec) return;

    PendingNewExplorerWindow req;
    req.sourceId = win_.windowId;
    req.directory = std::move(target);
    req.monitor = (win_.activeWindow() != nullptr) ? monitorForWindow(win_.activeWindow()) : win_.fullscreenMonitor;
    win_.shared->pendingNewExplorer = std::move(req);
}

void NavigationController::switchTab(const size_t idx) {
    if (!win_.thumbnailMode || idx >= win_.explorerTabs.size() || idx == win_.activeTabIndex) return;
    syncActiveTabState(win_.activeFolderPath());
    win_.activeTabIndex = idx;
    const ExplorerTab& tab = win_.explorerTabs[win_.activeTabIndex];
    const std::optional<std::filesystem::path> focus = tab.selectedPath.empty()
            ? std::nullopt
            : std::optional<std::filesystem::path>(tab.selectedPath);
    navigateDirectory(tab.directory, focus, false, tab.scrollY, /*maxPreloadMs=*/450);
}

void NavigationController::closeTab(const size_t idx, const int maxPreloadMs) {
    if (!win_.thumbnailMode || idx >= win_.explorerTabs.size()) return;
    if (win_.explorerTabs.size() <= 1) {
        win_.closeRequested = true;
        return;
    }
    const bool closingActive = (idx == win_.activeTabIndex);
    win_.explorerTabs.erase(win_.explorerTabs.begin() + static_cast<std::ptrdiff_t>(idx));
    if (win_.activeTabIndex >= win_.explorerTabs.size()) {
        win_.activeTabIndex = win_.explorerTabs.size() - 1;
    } else if (idx < win_.activeTabIndex) {
        win_.activeTabIndex--;
    }
    if (closingActive) {
        const ExplorerTab& tab = win_.explorerTabs[win_.activeTabIndex];
        const std::optional<std::filesystem::path> focus = tab.selectedPath.empty()
                ? std::nullopt
                : std::optional<std::filesystem::path>(tab.selectedPath);
        navigateDirectory(tab.directory, focus, false, tab.scrollY, maxPreloadMs);
    } else {
        win_.uiDirty = true;
        win_.needsRender = true;
    }
}

void NavigationController::cancelTabDrag() {
    if (!win_.tabDragging) return;
    win_.tabDragging = false;
    win_.tabDragOffsetX = 0.0f;
    win_.windowHost.setMouseCapture(win_.activeSlot, false);
    win_.uiDirty = true;
    win_.needsRender = true;
}

void NavigationController::detachTabToNewWindow(const size_t idx, const float clientDropX, const float clientDropY) {
    if (!win_.thumbnailMode || win_.shared == nullptr || idx >= win_.explorerTabs.size() || win_.explorerTabs.size() <= 1) return;
    syncActiveTabState(win_.activeFolderPath());
    const ExplorerTab& tab = win_.explorerTabs[idx];
    if (tab.directory.empty()) return;

    int screenX = 0;
    int screenY = 0;
    if (!platform::cursorScreenPos(screenX, screenY)) {
        if (!win_.windowHost.clientToScreen(win_.activeSlot,
                static_cast<int>(std::lround(clientDropX)),
                static_cast<int>(std::lround(clientDropY)),
                screenX, screenY)) {
            const WindowRect cur = win_.currentWindowRect();
            screenX = cur.x + 48;
            screenY = cur.y + 48;
        }
    }

    const WindowRect cur = win_.currentWindowRect();
    const platform::Rect work = platform::monitorWorkAreaAtPoint(screenX, screenY);
    const int w = std::clamp(cur.width, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.width));
    const int h = std::clamp(cur.height, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.height));
    const int grabX = std::clamp(static_cast<int>(std::lround(win_.tabDragGrabOffsetX)), 16, 180);
    const int grabY = 20;

    PendingTearOff req;
    req.sourceId = win_.windowId;
    req.tabIndex = idx;
    req.tab = tab;
    req.rect = {screenX - grabX, screenY - grabY, w, h};
    req.grabX = grabX;
    req.grabY = grabY;
    req.thumbCellSize = win_.thumbLayout.cellSize;
    req.navPaneWidthDip = win_.navPaneWidthDip;
    req.chromeVisible = win_.explorerChromeVisible;
    req.captionsVisible = win_.thumbCaptionsVisible;
    req.galleryMode = win_.thumbGalleryMode;
    req.useMoviePosters = win_.useMoviePosters;
    req.onlineMediaArt = win_.onlineMediaArt;
    req.sortOrder = win_.folderIndex.sortOrder();
    req.sortAscending = win_.folderIndex.sortAscending();
    win_.shared->pendingTearOff = std::move(req);
}

void NavigationController::toggleChrome() {
    if (!win_.thumbnailMode) return;
    win_.explorerChromeVisible = !win_.explorerChromeVisible;
    const bool savedChrome = win_.explorerChromeVisible;
    updateFolderSettings([savedChrome](AppSettings& s) { s.explorerChromeVisible = savedChrome; });
    const int fbW = win_.active().viewportWidth;
    const int fbH = win_.active().viewportHeight;
    prepareExplorerStateAndRegions(fbW, fbH);
    win_.thumbGrid.ensureSelectedVisible(fbW, fbH);
    win_.thumbQueueDirty = true;
    win_.thumbGridDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
    if (!win_.explorerChromeVisible) {
        win_.modals.showToast("Minimal Mode", "Press N to restore navigation", ModalTone::Info);
    }
}

void NavigationController::toggleThumbCaptions() {
    if (!win_.thumbnailMode) return;
    win_.thumbCaptionsVisible = !win_.thumbCaptionsVisible;
    const bool savedCaptions = win_.thumbCaptionsVisible;
    updateFolderSettings([savedCaptions](AppSettings& s) { s.thumbCaptionsVisible = savedCaptions; });
    win_.thumbGridDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void NavigationController::setThumbGalleryMode(const bool enabled) {
    if (!win_.thumbnailMode || win_.thumbGalleryMode == enabled) return;
    win_.thumbGalleryMode = enabled;
    win_.cachedGalleryValid = false;
    if (win_.thumbGalleryMode) {
        win_.thumbGrid.populateAspectRatios(/*probeUncachedImages=*/true);
    }
    updateFolderSettings([enabled](AppSettings& s) { s.thumbGalleryMode = enabled; });
    const int fbW = win_.active().viewportWidth;
    const int fbH = win_.active().viewportHeight;
    prepareExplorerStateAndRegions(fbW, fbH);
    win_.thumbGrid.ensureSelectedVisible(fbW, fbH);
    win_.thumbQueueDirty = true;
    win_.thumbGridDirty = true;
    win_.starDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void NavigationController::scheduleMediaArtForCurrentFolder() {
    if (win_.shared == nullptr || !win_.thumbnailMode) return;
    if (!win_.onlineMediaArt) {
        win_.shared->mediaArt.cancelWindow(win_.windowId);
        return;
    }
    std::vector<media_art::MediaArtJobItem> items;
    items.reserve(win_.thumbFiles.size());
    for (size_t i = 0; i < win_.thumbFiles.size(); i++) {
        if (win_.isThumbDirectory(i) || !isSupportedVideoExtension(win_.thumbFiles[i])) continue;
        // Skip items that already have media art loaded for this folder generation.
        if (const auto it = win_.thumbFileToSlot.find(i); it != win_.thumbFileToSlot.end()) {
            const ThumbGpuSlot& gs = win_.thumbGpuSlots[it->second];
            if (gs.occupied && gs.folderGeneration == win_.thumbFolderGen && gs.fromMediaArt) {
                continue;
            }
        }
        items.push_back({i, win_.thumbFiles[i], false});
    }
    const MediaArtMode mode = win_.useMoviePosters
            ? MediaArtMode::MoviePoster
            : MediaArtMode::LandscapeCard;
    win_.shared->mediaArt.enqueueFolderItems(
            win_.windowId,
            win_.thumbFolderGen,
            mode,
            win_.explorerTheme.contentBg.r,
            win_.explorerTheme.contentBg.g,
            win_.explorerTheme.contentBg.b,
            std::move(items));
}

void NavigationController::setOnlineMediaArt(const bool enabled) {
    if (!win_.thumbnailMode || win_.onlineMediaArt == enabled) return;
    win_.thumbGrid.stopVideoPreview();
    win_.onlineMediaArt = enabled;
    win_.thumbCache.setOnlineMediaArt(enabled);
    updateFolderSettings([enabled](AppSettings& s) { s.onlineMediaArt = enabled; });
    if (!enabled && win_.shared != nullptr) {
        win_.shared->mediaArt.cancelWindow(win_.windowId);
    }

    for (size_t i = 0; i < win_.thumbFiles.size(); i++) {
        if (win_.isThumbDirectory(i) || !isSupportedVideoExtension(win_.thumbFiles[i])) continue;
        if (const auto it = win_.thumbFileToSlot.find(i); it != win_.thumbFileToSlot.end()) {
            const uint32_t slotIdx = it->second;
            win_.thumbGpuSlots[slotIdx].occupied = false;
            win_.thumbGpuSlots[slotIdx].packedQuadrant = false;
            win_.thumbGpuSlots[slotIdx].fromMediaArt = false;
            win_.thumbGpuSlots[slotIdx].isMoviePoster = false;
            win_.thumbGpuSlots[slotIdx].pathKey.clear();
            win_.thumbFileToSlot.erase(it);
        }
        win_.thumbFailedIndices.erase(i);
        if (win_.shared != nullptr) {
            win_.shared->aspectRatioCache.erase(utf8FromPath(win_.thumbFiles[i]));
        }
    }

    win_.thumbFolderGen++;
    for (auto& gs : win_.thumbGpuSlots) {
        if (gs.occupied) gs.folderGeneration = win_.thumbFolderGen;
    }
    win_.thumbAspectGen++;
    win_.cachedGalleryValid = false;
    win_.thumbCache.setFolder(win_.thumbFolderGen, win_.thumbFiles);
    scheduleMediaArtForCurrentFolder();
    win_.thumbQueueDirty = true;
    win_.thumbGridDirty = true;
    win_.starDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void NavigationController::setUseMoviePosters(const bool enabled) {
    if (!win_.thumbnailMode || win_.useMoviePosters == enabled) return;
    win_.thumbGrid.stopVideoPreview();
    win_.useMoviePosters = enabled;
    win_.thumbCache.setUseMoviePosters(enabled);
    updateFolderSettings([enabled](AppSettings& s) { s.useMoviePosters = enabled; });

    // Evict video slots so they cleanly switch between widescreen cards and vertical
    // movie posters while keeping folders, images, PDFs, and audio resident in VRAM.
    for (size_t i = 0; i < win_.thumbFiles.size(); i++) {
        if (win_.isThumbDirectory(i) || !isSupportedVideoExtension(win_.thumbFiles[i])) continue;
        if (const auto it = win_.thumbFileToSlot.find(i); it != win_.thumbFileToSlot.end()) {
            const uint32_t slotIdx = it->second;
            win_.thumbGpuSlots[slotIdx].occupied = false;
            win_.thumbGpuSlots[slotIdx].packedQuadrant = false;
            win_.thumbGpuSlots[slotIdx].fromMediaArt = false;
            win_.thumbGpuSlots[slotIdx].isMoviePoster = false;
            win_.thumbGpuSlots[slotIdx].pathKey.clear();
            win_.thumbFileToSlot.erase(it);
        }
        win_.thumbFailedIndices.erase(i);
        if (win_.shared != nullptr) {
            win_.shared->aspectRatioCache.erase(utf8FromPath(win_.thumbFiles[i]));
        }
        // Keep each video's current aspect ratio until its decoded thumbnail/poster supplies the true dimensions.
    }

    win_.thumbFolderGen++;
    for (auto& gs : win_.thumbGpuSlots) {
        if (gs.occupied) gs.folderGeneration = win_.thumbFolderGen;
    }
    win_.thumbAspectGen++;
    win_.cachedGalleryValid = false;
    win_.thumbCache.setFolder(win_.thumbFolderGen, win_.thumbFiles);
    scheduleMediaArtForCurrentFolder();
    win_.thumbQueueDirty = true;
    win_.thumbGridDirty = true;
    win_.starDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void NavigationController::promptTmdbApiKey() {
    if (win_.shared == nullptr) return;
    ModalDialogConfig cfg;
    cfg.tone = ModalTone::Info;
    cfg.title = "TMDB API Key";
    cfg.message = "Optional: paste a free TMDB Developer API key (v3 key or v4 Read Access Token) from "
                  "themoviedb.org for 16:9 studio backdrops and title logos. Leave blank to use the built-in "
                  "free sources (Apple iTunes, Wikipedia, and TVmaze).";
    cfg.confirmLabel = "Save";
    cfg.cancelLabel = "Cancel";
    cfg.hasInput = true;
    cfg.initialInput = win_.shared->mediaArt.tmdbApiKey();
    cfg.selectStemOnly = false;

    win_.modals.openModalDialog(std::move(cfg), nullptr,
            [this](const bool accepted, std::string key, bool) {
                if (!accepted || win_.shared == nullptr) return;
                while (!key.empty() && std::isspace(static_cast<unsigned char>(key.front()))) key.erase(key.begin());
                while (!key.empty() && std::isspace(static_cast<unsigned char>(key.back()))) key.pop_back();

                if (!SettingsStore::saveTmdbApiKey(key)) {
                    win_.modals.showToast("Save Failed", "Could not save TMDB API key to settings.ini", ModalTone::Danger, 3200);
                    return;
                }
                win_.shared->mediaArt.setTmdbApiKey(key);
                for (auto& w : win_.shared->windows) {
                    if (w && w->thumbnailMode) {
                        w->nav.scheduleMediaArtForCurrentFolder();
                        w->uiDirty = true;
                        w->needsRender = true;
                    }
                }
                win_.modals.showToast(
                        key.empty() ? "TMDB Key Cleared" : "TMDB Key Saved",
                        key.empty() ? "Using built-in free media art sources (iTunes, Wikipedia, TVmaze)"
                                    : "Fetching TMDB backdrops, logos, and posters in the background",
                        ModalTone::Positive, 2800);
            });
}

void NavigationController::setThumbCellSizePreset(const int px) {
    if (!win_.thumbnailMode) return;
    const int clamped = std::clamp(px, 96, 512);
    if (win_.thumbLayout.cellSize == clamped) return;
    win_.thumbLayout.cellSize = clamped;
    win_.cachedGalleryValid = false;
    updateFolderSettings([clamped](AppSettings& s) { s.thumbCellSize = clamped; });
    win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
    win_.thumbQueueDirty = true;
    win_.thumbGridDirty = true;
    win_.starDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void NavigationController::toggleMaximize() {
    if (!win_.thumbnailMode || win_.activeWindow() == nullptr) return;
    if (win_.explorerMaximized) {
        win_.explorerMaximized = false;
        win_.renderer.applyExplorerRoundedCorners();
        const WindowRect target = (win_.explorerRestoreRect.width >= 200 && win_.explorerRestoreRect.height >= 200)
                ? win_.explorerRestoreRect
                : defaultExplorerWindowRect(monitorForWindow(win_.activeWindow()));
        win_.renderer.swapToStandby(target, std::nullopt);
    } else {
        win_.explorerRestoreRect = win_.currentWindowRect();
        win_.explorerMaximized = true;
        win_.renderer.applyExplorerRoundedCorners();
        const platform::Rect work = win_.windowHost.monitorWorkAreaForSlot(win_.activeSlot);
        const WindowRect target{work.x, work.y, work.width, work.height};
        win_.renderer.swapToStandby(target, std::nullopt);
    }
}

void NavigationController::refreshCurrentFolder() {
    const std::filesystem::path dir = win_.activeFolderPath();
    if (dir.empty()) return;
    const std::filesystem::path prevFocus = win_.thumbGrid.focusedPath();
    // Invalidate cached GPU slots for the current folder so manual Refresh reloads changed files.
    for (const auto& [idx, slotIdx] : win_.thumbFileToSlot) {
        win_.thumbGpuSlots[slotIdx].occupied = false;
        win_.thumbGpuSlots[slotIdx].packedQuadrant = false;
        win_.thumbGpuSlots[slotIdx].pathKey.clear();
    }
    win_.thumbFileToSlot.clear();
    win_.thumbFailedIndices.clear();
    if (win_.folderIndex.directory().empty()) {
        win_.folderIndex.setDirectory(dir);
    } else {
        win_.folderIndex.refresh(std::nullopt);
    }
    if (win_.thumbnailMode) {
        win_.thumbGrid.ensureResourcesInitialized();
    }
    win_.favorites.reloadIfChanged();
    win_.folderWatcher.clearPending();
    const std::optional<std::filesystem::path> focusOpt =
            prevFocus.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevFocus);
    win_.filters.syncThumbFilesFromFolderIndex(focusOpt, win_.thumbSelected);
    // Always bump generation and re-register with thumbCache even when the file list is unchanged
    // so cleared GPU slots are re-decoded cleanly and scheduleVisibleThumbnails() never early-returns.
    win_.thumbFolderGen++;
    for (auto& gs : win_.thumbGpuSlots) {
        if (gs.occupied) gs.folderGeneration = win_.thumbFolderGen;
    }
    win_.thumbCache.setFolder(win_.thumbFolderGen, win_.thumbFiles);
    scheduleMediaArtForCurrentFolder();
    win_.thumbGrid.populateAspectRatios(/*probeUncachedImages=*/win_.thumbGalleryMode);
    win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
    win_.thumbQueueDirty = true;
    win_.thumbGridDirty = true;
    win_.starDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void NavigationController::navigateToParentFolder() {
    if (win_.modals.isTransferInProgress()) return;
    const std::filesystem::path curDir = win_.activeFolderPath();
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
    navigateDirectory(parent, curDir, true);
}

void NavigationController::enterThumbnailMode() {
    if (win_.thumbnailMode || win_.showingEmptyMessage || win_.activeWindow() == nullptr) return;
    if (!win_.folderIndex.isReady()) {
        win_.modals.showToast("Indexing Folder", "Please wait while files are scanned.", ModalTone::Warning);
        return;
    }
    win_.imageView.stopSlideshow(false);
    win_.thumbGrid.ensureResourcesInitialized();
    win_.renderer.ensureUiResourcesInitialized();

    const MonitorBounds monitor = (win_.fullscreen || win_.blackBackground)
            ? win_.fullscreenMonitor
            : monitorForWindow(win_.activeWindow());
    win_.fullscreen = false;
    if (win_.viewSizeMode == ViewSizeMode::Fullscreen) {
        win_.viewSizeMode = ViewSizeMode::Fit80;
    }
    win_.thumbnailMode = true;
    win_.panningImage = false;
    win_.renderer.applyBackgroundClearColors();

    const std::optional<std::filesystem::path> focus =
            win_.currentFilePath.empty() ? std::nullopt : std::optional<std::filesystem::path>(win_.currentFilePath);
    win_.filters.syncThumbFilesFromFolderIndex(focus, win_.thumbDirCount + win_.folderIndex.currentIndex());

    const WindowRect targetRect = win_.hasExplorerSavedRect
            ? win_.explorerSavedRect
            : (win_.explorerChromeVisible
                    ? defaultExplorerWindowRect(monitor)
                    : centeredThumbWindowRect(win_.thumbFiles.size(), monitor, win_.thumbLayout));
    prepareExplorerStateAndRegions(targetRect.width, targetRect.height);
    win_.thumbScrollY = 0.0;
    win_.thumbGrid.ensureSelectedVisible(targetRect.width, targetRect.height);
    win_.thumbGrid.preloadVisibleBeforePresent(targetRect.width, targetRect.height, 90);
    win_.renderer.setSceneMode(true);
    win_.renderer.swapToStandby(targetRect, std::nullopt);
    log("Entered Explorer/Thumbnail mode: " + utf8FromPath(win_.activeFolderPath())
            + " (items=" + std::to_string(win_.thumbFiles.size())
            + ", dirs=" + std::to_string(win_.thumbDirCount) + ")");
}

void NavigationController::exitThumbnailModeAndOpenSelected(
        const bool toggledByKey,
        const std::optional<ViewSizeMode> initialViewSizeMode,
        const bool startSlideshow) {
    if (!win_.thumbnailMode) return;
    win_.thumbGrid.stopVideoPreview();
    if (win_.thumbSelected < win_.thumbFiles.size() && win_.isThumbDirectory(win_.thumbSelected)) {
        if (!toggledByKey || !win_.hasLoadedImage) {
            navigateDirectory(win_.thumbFiles[win_.thumbSelected], std::nullopt, true);
            return;
        }
        // Pressed T while hovering a folder tile -> return to previously open image cleanly.
        if (!win_.explorerMaximized) {
            win_.explorerSavedRect = win_.currentWindowRect();
            win_.hasExplorerSavedRect = (win_.explorerSavedRect.width >= 200 && win_.explorerSavedRect.height >= 200);
        }
        win_.thumbCache.clearPending();
        if (win_.shared != nullptr) win_.shared->mediaArt.cancelWindow(win_.windowId);
        win_.thumbnailMode = false;
        win_.renderer.setSceneMode(false);
        win_.renderer.applyBackgroundClearColors();
        const MonitorBounds monitor = monitorForWindow(win_.activeWindow());
        if (win_.blackBackground) {
            win_.fullscreenMonitor = monitor;
            const WindowRect monRect{
                    monitor.x, monitor.y,
                    monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
            win_.renderer.swapToStandby(monRect, std::nullopt);
            return;
        }
        const int contentW = win_.imageWidth > 0 ? win_.imageWidth : DEFAULT_WINDOW_WIDTH;
        const int contentH = win_.imageHeight > 0 ? win_.imageHeight : DEFAULT_WINDOW_HEIGHT;
        const ViewSizeMode nonFsMode = (win_.viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect rect = windowRectForImage(contentW, contentH, monitor, nonFsMode);
        win_.renderer.swapToStandby(rect, std::nullopt);
        return;
    }
    // Non-directory files: resolve Windows .lnk shortcuts to folders/images directly inside epsydo,
    // and open other files/apps/virtual shortcuts in their default Windows application.
    std::filesystem::path imageToOpen;
    if (!toggledByKey && win_.thumbSelected >= win_.thumbDirCount && win_.thumbSelected < win_.thumbFiles.size()) {
        const std::filesystem::path chosen = win_.thumbFiles[win_.thumbSelected];
        if (FolderIndex::isSupportedImageExtension(chosen)) {
            imageToOpen = chosen;
        } else if (initialViewSizeMode.has_value() || startSlideshow) {
            // Image presentation commands (Fullscreen, Actual Size, Slideshow) must never invoke the OS shell launcher.
            return;
        } else {
            const platform::ShellShortcutInfo lnk = platform::resolveShellShortcut(chosen);
            if (lnk.isShortcut) {
                if (!lnk.hasArguments && lnk.targetExists && lnk.targetIsDirectory) {
                    navigateDirectory(lnk.targetPath, std::nullopt, true);
                    return;
                }
                if (!lnk.hasArguments && lnk.targetExists && !lnk.targetIsDirectory &&
                    FolderIndex::isSupportedImageExtension(lnk.targetPath)) {
                    imageToOpen = lnk.targetPath;
                } else if (lnk.hasTargetPath && !lnk.targetExists) {
                    win_.modals.showToast("Broken Shortcut", "Target not found: " + utf8FromPath(lnk.targetPath),
                            ModalTone::Warning, 3000);
                    return;
                } else {
                    win_.thumbGrid.stopVideoPreview();
                    if (!platform::openFileWithDefaultApp(chosen)) {
                        win_.modals.showToast("Open Failed", "Could not open " + utf8FromPath(chosen.filename()),
                                ModalTone::Danger, 2800);
                    }
                    return;
                }
            } else {
                win_.thumbGrid.stopVideoPreview();
                if (!platform::openFileWithDefaultApp(chosen)) {
                    win_.modals.showToast("Open Failed", "Could not open " + utf8FromPath(chosen.filename()),
                            ModalTone::Danger, 2800);
                }
                return;
            }
        }
    }
    // Double-clicking (or pressing Enter on) an image opens it in its own borderless Image View
    // window while keeping the Explorer folder view open underneath!
    if (!toggledByKey && win_.shared != nullptr && !imageToOpen.empty()) {
        PendingOpenImage req;
        req.sourceId = win_.windowId;
        req.imagePath = imageToOpen;
        req.monitor = (win_.activeWindow() != nullptr) ? monitorForWindow(win_.activeWindow()) : win_.fullscreenMonitor;
        req.sortOrder = win_.folderIndex.sortOrder();
        req.sortAscending = win_.folderIndex.sortAscending();
        req.thumbCellSize = win_.thumbLayout.cellSize;
        req.navPaneWidthDip = win_.navPaneWidthDip;
        req.chromeVisible = win_.explorerChromeVisible;
        req.captionsVisible = win_.thumbCaptionsVisible;
        req.galleryMode = win_.thumbGalleryMode;
        req.useMoviePosters = win_.useMoviePosters;
        req.onlineMediaArt = win_.onlineMediaArt;
        req.initialViewSizeMode = initialViewSizeMode;
        req.startSlideshow = startSlideshow;
        win_.shared->pendingOpenImage = std::move(req);
        return;
    }
    if (!win_.explorerMaximized) {
        win_.explorerSavedRect = win_.currentWindowRect();
        win_.hasExplorerSavedRect = (win_.explorerSavedRect.width >= 200 && win_.explorerSavedRect.height >= 200);
    }
    if (win_.blackBackground) {
        win_.fullscreenMonitor = monitorForWindow(win_.activeWindow());
    }
    if (win_.thumbSelected >= win_.thumbDirCount && win_.thumbSelected < win_.thumbFiles.size() &&
        FolderIndex::isSupportedImageExtension(win_.thumbFiles[win_.thumbSelected])) {
        const std::filesystem::path chosen = win_.thumbFiles[win_.thumbSelected];
        win_.imageView.selectFolderIndexByPath(chosen);
        if (win_.imageView.loadImage(chosen, true, false)) return;
    }
    // Fallback if no images exist in folder or selected failed to decode.
    if (!win_.hasLoadedImage) return;
    win_.thumbCache.clearPending();
    if (win_.shared != nullptr) win_.shared->mediaArt.cancelWindow(win_.windowId);
    win_.thumbnailMode = false;
    win_.renderer.setSceneMode(false);
    win_.renderer.applyBackgroundClearColors();
    const MonitorBounds monitor = win_.blackBackground ? win_.fullscreenMonitor : monitorForWindow(win_.activeWindow());
    if (win_.blackBackground) {
        const WindowRect monRect{
                monitor.x, monitor.y,
                monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
        win_.renderer.swapToStandby(monRect, std::nullopt);
        return;
    }
    const int contentW = (win_.hasLoadedImage && win_.imageWidth > 0) ? win_.imageWidth : DEFAULT_WINDOW_WIDTH;
    const int contentH = (win_.hasLoadedImage && win_.imageHeight > 0) ? win_.imageHeight : DEFAULT_WINDOW_HEIGHT;
    const ViewSizeMode nonFsMode = (win_.viewSizeMode == ViewSizeMode::Actual)
            ? ViewSizeMode::Actual
            : ViewSizeMode::Fit80;
    const WindowRect rect = windowRectForImage(contentW, contentH, monitor, nonFsMode);
    win_.renderer.swapToStandby(rect, std::nullopt);
}

void NavigationController::openDirectoryInThumbnails(const std::filesystem::path& dirPath) {
    const std::filesystem::path cleanDir = stripTrailingSeparators(dirPath);
    FolderIndex probe;
    probe.setSortOrder(win_.folderIndex.sortOrder(), std::nullopt, win_.folderIndex.sortAscending());
    probe.setDirectory(cleanDir);
    if (probe.allDirectories().empty() && probe.allFiles().empty() && probe.allOtherFiles().empty()) {
        showUserMessage("No supported files or folders found in: " + utf8FromPath(cleanDir), true);
        return;
    }
    navigateDirectory(cleanDir);
}
