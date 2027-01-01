#include "explorer/explorer_window.hpp"
#include "media/metadata.hpp"
#include "explorer/view_mode/empty_folder_view_mode.hpp"
#include "explorer/view_mode/explorer_view_mode.hpp"
#include "explorer/view_mode/image_view_mode.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>

// =============================================================================
// Explorer UI control tree, chrome hit-testing & rendering
// =============================================================================

void ExplorerWindow::setupUiTree() {
    auto rootDock = std::make_unique<DockLayout>(rootControl);
    DockLayout* dock = rootDock.get();
    setLayoutManager(std::move(rootDock));

    controls.tabBar = rootControl.emplaceChild<UiTabBar>();
    dock->setDock(controls.tabBar, UiDock::Top);

    controls.addressBar = rootControl.emplaceChild<UiAddressBar>();
    dock->setDock(controls.addressBar, UiDock::Top);

    controls.commandToolbar = rootControl.emplaceChild<UiToolbar>();
    dock->setDock(controls.commandToolbar, UiDock::Top);

    controls.statusBar = rootControl.emplaceChild<UiStatusBar>();
    dock->setDock(controls.statusBar, UiDock::Bottom);

    controls.bodySplit = rootControl.emplaceChild<UiSplitPane>(UiAxis::Horizontal);
    dock->setDock(controls.bodySplit, UiDock::Fill);
    controls.bodySplit->splitLayout().minFirstDip = 140.0f;
    controls.bodySplit->splitLayout().maxFirstFraction = 0.45f;
    controls.bodySplit->splitLayout().collapseBelowDip = 420.0f;

    controls.navTree = controls.bodySplit->emplaceChild<UiTreeView>();
    controls.gridArea = controls.bodySplit->emplaceChild<UiInteractiveControl>();
    auto gridDock = std::make_unique<DockLayout>(*controls.gridArea);
    DockLayout* gDock = gridDock.get();
    controls.gridArea->setLayoutManager(std::move(gridDock));
    controls.gridScrollbar = controls.gridArea->emplaceChild<UiScrollbar>();
    gDock->setDock(controls.gridScrollbar, UiDock::Fill);

    // ---- Wire Tab Bar events ----
    controls.tabBar->onMinimizeClicked = [this]() { windowHost.minimizeWindow(); };
    controls.tabBar->onMaximizeClicked = [this]() { nav.toggleMaximize(); };
    controls.tabBar->onCloseClicked = [this]() { closeRequested = true; };
    controls.tabBar->onNewTabClicked = [this]() { nav.openNewTab(platform::userHomeDir()); };
    controls.tabBar->onTabCloseClicked = [this](const int idx) {
        if (idx >= 0) nav.closeTab(static_cast<size_t>(idx));
    };
    controls.tabBar->onTabMiddleClicked = [this](const int idx) {
        if (idx >= 0) nav.closeTab(static_cast<size_t>(idx));
    };
    controls.tabBar->onTabPressed = [this](const int idx, const float mx, const float my) {
        if (idx < 0 || static_cast<size_t>(idx) >= explorerTabs.size()) return;
        nav.switchTab(static_cast<size_t>(idx));
        tabDragging = true;
        tabDragIndex = static_cast<size_t>(idx);
        tabDragStartX = mx;
        tabDragStartY = my;
        tabDragOffsetX = 0.0f;
        tabDragDetachThresholdDip = 10.0f;
        if (tabDragIndex < controls.tabBar->tabRects.size()) {
            tabDragGrabOffsetX = std::clamp(
                    mx - controls.tabBar->tabRects[tabDragIndex].x0, 16.0f, 180.0f);
        } else {
            tabDragGrabOffsetX = 60.0f;
        }
        controls.tabBar->setTabDragActive(true);
        windowHost.setMouseCapture(surface.activeSlot, true);
    };
    controls.tabBar->onTabDragMove = [this](const float mx, const float my) {
        if (!tabDragging) return;
        if (!platform::isPrimaryMouseButtonDown()) {
            nav.cancelTabDrag();
            return;
        }
        if (explorerTabs.size() <= 1) {
            if (std::hypot(mx - tabDragStartX, my - tabDragStartY) > 6.0f) {
                const int grabX = std::clamp(static_cast<int>(std::lround(tabDragStartX)), 12,
                        std::max(12, active().viewportWidth - 12));
                const int grabY = std::clamp(static_cast<int>(std::lround(tabDragStartY)), 8, 44);
                nav.cancelTabDrag();
                if (runtime != nullptr && runtime->windows.size() > 1) {
                    tearOffDragActive = true;
                    tearOffDragGrabX = grabX;
                    tearOffDragGrabY = grabY;
                    tearOffSourceWindowId = INVALID_WINDOW_ID;
                    tearOffLeftSourceTabBar = true;
                    tearOffLastWinX = INT32_MIN;
                    tearOffLastWinY = INT32_MIN;
                } else {
                    windowHost.beginWindowDrag(surface.activeSlot);
                }
            }
            return;
        }

        const float dpi = std::clamp(currentDpiScale(), 1.0f, 3.0f);
        const UiRect& tb = controls.tabBar->bounds();
        if ((tabDragStartY < tb.y0 || tabDragStartY > tb.y1) && my >= tb.y0 && my <= tb.y1) {
            tabDragStartY = my;
        }
        const float detachPx = std::round(tabDragDetachThresholdDip * dpi);
        const float dy = my - tabDragStartY;
        const bool movingIntoBar =
                (tabDragStartY > tb.y1 && dy < 0.0f) ||
                (tabDragStartY < tb.y0 && dy > 0.0f);
        const bool pulledOffTabBar =
                (!movingIntoBar && std::abs(dy) >= detachPx) ||
                (mx < -detachPx) ||
                (mx > static_cast<float>(active().viewportWidth) + detachPx);
        if (pulledOffTabBar) {
            const size_t draggedIdx = tabDragIndex;
            nav.cancelTabDrag();
            nav.detachTabToNewWindow(draggedIdx, mx, my);
            return;
        }

        const auto& tabRects = controls.tabBar->tabRects;
        if (tabDragIndex < tabRects.size()) {
            tabDragOffsetX = mx - tabDragStartX;
            const UiRect& curTabR = tabRects[tabDragIndex];
            const float draggedCenter = (curTabR.x0 + curTabR.x1) * 0.5f + tabDragOffsetX;
            if (tabDragIndex > 0) {
                const UiRect& leftR = tabRects[tabDragIndex - 1];
                if (draggedCenter < (leftR.x0 + leftR.x1) * 0.5f) {
                    const float pitch = curTabR.x0 - leftR.x0;
                    std::swap(explorerTabs[tabDragIndex], explorerTabs[tabDragIndex - 1]);
                    tabDragIndex--;
                    activeTabIndex = tabDragIndex;
                    tabDragStartX -= pitch;
                    tabDragOffsetX = mx - tabDragStartX;
                }
            }
            if (tabDragIndex + 1 < explorerTabs.size() && tabDragIndex + 1 < tabRects.size()) {
                const UiRect& rightR = tabRects[tabDragIndex + 1];
                if (draggedCenter > (rightR.x0 + rightR.x1) * 0.5f) {
                    const float pitch = rightR.x0 - curTabR.x0;
                    std::swap(explorerTabs[tabDragIndex], explorerTabs[tabDragIndex + 1]);
                    tabDragIndex++;
                    activeTabIndex = tabDragIndex;
                    tabDragStartX += pitch;
                    tabDragOffsetX = mx - tabDragStartX;
                }
            }
        }
        uiDirty = true;
        needsRender = true;
    };
    controls.tabBar->onTabDragEnd = [this]() { nav.cancelTabDrag(); };

    // ---- Wire Address Bar, Breadcrumbs & Search Box events ----
    controls.addressBar->onNavButtonClicked = [this](const UiAddressBarPart part) {
        switch (part) {
            case UiAddressBarPart::Back: nav.navigateBackInTab(); break;
            case UiAddressBarPart::Forward: nav.navigateForwardInTab(); break;
            case UiAddressBarPart::Up: nav.navigateToParentFolder(); break;
            case UiAddressBarPart::Refresh: commands.enqueue(WindowCommandKind::RefreshFolder); break;
            default: break;
        }
    };
    controls.addressBar->breadcrumbBar->onSegmentClicked = [this](const int idx, const bool middleClick) {
        if (idx >= 0 && static_cast<size_t>(idx) < breadcrumbs.segmentCount()) {
            const std::filesystem::path& target = breadcrumbs.targetPath(static_cast<size_t>(idx));
            if (middleClick) nav.openNewTab(target);
            else nav.navigateDirectory(target, std::nullopt, true);
        }
    };

    controls.addressBar->searchBox->onFocusEntered = [this]() {
        modals.closeDropdown();
    };
    controls.addressBar->searchBox->onTextChanged = [this](const std::string& text) {
        filters.searchQuery = text;
        filters.applyAndRefresh(true);
    };

    // ---- Wire Command Toolbar events ----
    auto invokeToolbar = [this](const int actionId) {
        commands.handleToolbarAction(static_cast<ExplorerToolbarAction>(actionId));
    };
    controls.commandToolbar->onButtonPressed = invokeToolbar;
    controls.commandToolbar->onButtonClicked = invokeToolbar;

    // ---- Wire Split Pane events ----
    controls.bodySplit->onSplitChanging = [this](const float newDip) {
        const int nextDip = std::clamp(static_cast<int>(std::lround(newDip)), 140, 520);
        if (nextDip != navPaneWidthDip) {
            navPaneWidthDip = nextDip;
            nav.prepareExplorerStateAndRegions(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            uiDirty = true;
            needsRender = true;
        }
    };
    controls.bodySplit->onSplitChanged = [this](const float) {
        const int savedNavW = navPaneWidthDip;
        nav.updateFolderSettings([savedNavW](AppSettings& s) { s.navPaneWidthDip = savedNavW; });
    };

    // ---- Wire Navigation Tree & its Scrollbar events ----
    controls.navTree->onToggleExpand = [this](const uint64_t nodeId) {
        commands.handleNavTreeAction(nodeId, /*toggleOnly=*/true, /*middleClick=*/false);
    };
    controls.navTree->onActivate = [this](const uint64_t nodeId, const bool middleClick) {
        commands.handleNavTreeAction(nodeId, /*toggleOnly=*/false, middleClick);
    };
    controls.navTree->onScrollWheel = [this](const float dy) {
        const float step = std::max(28.0f, controls.navTree->rowHeight * 2.5f);
        const float next = std::clamp(navScrollY - dy * step, 0.0f, controls.navTree->maxScrollY);
        if (std::abs(next - navScrollY) > 0.25f) {
            navScrollY = next;
            uiDirty = true;
            needsRender = true;
        }
    };
    controls.navTree->scrollbar->arrowStepProvider = [this]() {
        return static_cast<double>(std::max(28.0f, controls.navTree->rowHeight * 3.0f));
    };
    controls.navTree->scrollbar->onScrollChanged = [this](const double nextScrollY) {
        const float next = static_cast<float>(std::clamp(nextScrollY, 0.0, static_cast<double>(controls.navTree->maxScrollY)));
        if (std::abs(next - navScrollY) > 0.1f) {
            navScrollY = next;
            uiDirty = true;
            needsRender = true;
        }
    };

    // ---- Wire Thumbnail Grid Area & its Scrollbar events ----
    controls.gridScrollbar->arrowStepProvider = [this]() {
        return static_cast<double>(std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap)) * 0.6;
    };
    controls.gridScrollbar->onScrollChanged = [this](const double nextScrollY) {
        const double next = std::clamp(nextScrollY, 0.0, gridMaxScrollY);
        if (std::abs(next - thumbScrollY) > 0.25) {
            thumbScrollY = next;
            thumbQueueDirty = true;
            thumbGridDirty = true;
            uiDirty = true;
            needsRender = true;
        }
    };
    controls.gridArea->onCursorShape = [this]() {
        return (hoveredThumbIdx >= 0) ? platform::CursorShape::Hand : platform::CursorShape::Arrow;
    };
    controls.gridArea->onMouseMoveCb = [this](const float x, const float y) -> bool {
        hoveredThumbIdx = thumbGrid.hitTest(static_cast<int>(x), static_cast<int>(y));
        thumbGrid.updateVideoHoverTarget(hoveredThumbIdx);
        return true;
    };
    controls.gridArea->onMouseLeaveCb = [this]() {
        hoveredThumbIdx = -1;
        thumbGrid.updateVideoHoverTarget(-1);
    };
    controls.gridArea->onMouseDownCb = [this](const float x, const float y, const int button, const int mods) -> bool {
        if (button != GLFW_MOUSE_BUTTON_LEFT && button != GLFW_MOUSE_BUTTON_MIDDLE) return false;
        const bool middleClick = (button == GLFW_MOUSE_BUTTON_MIDDLE);
        const int hit = thumbGrid.hitTest(static_cast<int>(x), static_cast<int>(y));
        const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0;
        const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
        if (hit < 0) {
            if (!middleClick && !ctrl && !shift) thumbGrid.clearSelection();
            return true;
        }
        const size_t hitIdx = static_cast<size_t>(hit);
        if (middleClick) {
            if (hitIdx < thumbFiles.size()) {
                if (isThumbDirectory(hitIdx)) {
                    nav.openNewTab(thumbFiles[hitIdx]);
                } else {
                    const platform::ShellShortcutInfo lnk = platform::resolveShellShortcut(thumbFiles[hitIdx]);
                    if (lnk.isShortcut && !lnk.hasArguments && lnk.targetExists && lnk.targetIsDirectory) {
                        nav.openNewTab(lnk.targetPath);
                    }
                }
            }
            return true;
        }
        if (ctrl || shift) {
            thumbGrid.selectIndex(hitIdx, false,
                    !shift ? SelectMode::Toggle : (ctrl ? SelectMode::AddRange : SelectMode::Range));
            lastClickedThumb = static_cast<size_t>(-1);
            pendingDoubleClickOpen = false;
            return true;
        }
        const auto now = std::chrono::steady_clock::now();
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastClickTime).count();
        const bool isDoubleClick = (hitIdx == lastClickedThumb &&
                elapsedMs >= 0 && elapsedMs <= static_cast<long long>(windowHost.doubleClickTimeMs()));
        lastClickedThumb = hitIdx;
        lastClickTime = now;
        thumbGrid.selectIndex(hitIdx, false);
        uiDirty = true;
        pendingDoubleClickOpen = isDoubleClick;
        return true;
    };
    controls.gridArea->onMouseUpCb = [this](const float x, const float y, const int button, const int) -> bool {
        if (button == GLFW_MOUSE_BUTTON_LEFT && std::exchange(pendingDoubleClickOpen, false)) {
            const int releaseHit = thumbGrid.hitTest(static_cast<int>(x), static_cast<int>(y));
            if (releaseHit >= 0 && static_cast<size_t>(releaseHit) == lastClickedThumb) {
                commands.enqueue(WindowCommandKind::OpenSelectedThumb);
            }
            return true;
        }
        return false;
    };
    controls.gridArea->onScrollCb = [this](const float, const float dy) -> bool {
        const int step = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
        pendingThumbScrollDelta -= static_cast<double>(dy) * static_cast<double>(step) * 0.5;
        return true;
    };

    // ---- Wire Status Bar events ----
    controls.statusBar->onZoomOut = [this]() {
        commands.enqueue(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, -24));
    };
    controls.statusBar->onZoomIn = [this]() {
        commands.enqueue(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, 24));
    };
}

platform::ChromeHit ExplorerWindow::hitTestChrome(const float px, const float py) const {
    int fbW = active().viewportWidth;
    int fbH = active().viewportHeight;
    if (fbW <= 0 || fbH <= 0) {
        windowHost.getClientSize(surface.activeSlot, fbW, fbH);
    }
    const float dpi = std::clamp(currentDpiScale(), 1.0f, 3.0f);
    const bool isCaption = explorerChromeVisible &&
            (controls.tabBar->hitTestPart(px, py).kind == UiTabBarHit::Kind::DragArea);
    return hitTestWindowChrome(fbW, fbH, dpi, explorerMaximized, px, py, isCaption);
}

void ExplorerWindow::renderExplorerUi(
        const int fbWidth, const int fbHeight,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices) {
    outVertices.clear();
    outIndices.clear();
    if (fbWidth <= 0 || fbHeight <= 0) return;
    outVertices.reserve(2048);
    outIndices.reserve(3072);

    const float dpi = std::clamp(currentDpiScale(), 1.0f, 3.0f);
    const int borderPx = computeBorderPx(dpi, explorerMaximized);
    UiMeshBuilder mb(fbWidth, fbHeight, outVertices, outIndices);
    const UiRenderContext rctx{font, theme, dpi};

    if (explorerChromeVisible) {
        auto& tv = controls.tabBar->visual;
        tv.windowFocused = explorerFocused;
        tv.maximized = explorerMaximized;
        tv.draggingTabIndex = tabDragging ? static_cast<int>(tabDragIndex) : -1;
        tv.draggingTabOffsetX = tabDragging ? tabDragOffsetX : 0.0f;
    }

    rootControl.render(mb, rctx);

    drawExplorerTileOverlays(
            mb, font, theme, dpi, gridRect(), thumbLayout.cellSize,
            thumbCaptionsVisible, thumbSelection.size(),
            currentVisibleCaptions, currentVisibleTvOverlays, currentSelectedTiles);

    // Draw anti-aliased favorite stars on visible favorited thumbnail tiles.
    if (!thumbFiles.empty() && !favorites.empty()) {
        const ThumbGridMetrics m = thumbGrid.computeMetrics(fbWidth, fbHeight);
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
        int firstRow = 0, lastRow = -1;
        m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
        const float starSize = std::clamp(static_cast<float>(thumbLayout.cellSize) * 0.14f, 18.0f, 30.0f);
        const float margin = 6.0f;
        const float gridTop = static_cast<float>(m.gridY);
        const float gridBot = static_cast<float>(m.gridY + m.gridH);
        for (int row = firstRow; row <= lastRow; row++) {
            size_t rowStart = 0, rowEnd = 0;
            m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
            for (size_t idx = rowStart; idx < rowEnd; idx++) {
                if (isThumbDirectory(idx)) continue;
                if (!favorites.contains(thumbFiles[idx])) continue;
                const ThumbTileBox box = m.tileAt(idx, thumbLayout.cellSize, pad);
                const float cellY = static_cast<float>(m.gridY) + box.y - static_cast<float>(thumbScrollY);
                const float x1 = box.x + box.w - margin;
                const float x0 = x1 - starSize;
                const float y0 = cellY + margin;
                const float y1 = y0 + starSize;
                if (y0 < gridTop || y1 > gridBot) continue;
                mb.star(x0, y0, x1, y1);
            }
        }
    }

    drawUiWindowBorder(mb, theme, fbWidth, fbHeight, dpi, borderPx, explorerFocused);
}

// =============================================================================
// ExplorerWindow core: view-mode dispatch, active path/title, theme & lifecycle
// =============================================================================

IViewMode& ExplorerWindow::activeViewMode() {
    static EmptyFolderViewMode sEmptyMode;
    static ExplorerViewMode sExplorerMode;
    static ImageViewMode sImageMode;
    if (showingEmptyMessage) return sEmptyMode;
    if (thumbnailMode) return sExplorerMode;
    return sImageMode;
}

const IViewMode& ExplorerWindow::activeViewMode() const {
    static const EmptyFolderViewMode sEmptyMode;
    static const ExplorerViewMode sExplorerMode;
    static const ImageViewMode sImageMode;
    if (showingEmptyMessage) return sEmptyMode;
    if (thumbnailMode) return sExplorerMode;
    return sImageMode;
}

std::filesystem::path ExplorerWindow::activeContextPath() const {
    return activeViewMode().activeContextPath(*this);
}

std::filesystem::path ExplorerWindow::activeContextFilePath() const {
    if (showingEmptyMessage) return {};
    if (thumbnailMode) {
        const std::optional<size_t> idx = thumbGrid.activeIndex();
        return (idx.has_value() && !isThumbDirectory(*idx)) ? thumbFiles[*idx] : std::filesystem::path{};
    }
    return currentFilePath;
}

std::filesystem::path ExplorerWindow::activeFolderPath() const {
    std::filesystem::path dir = folderIndex.directory();
    if (dir.empty()) {
        const std::filesystem::path target = activeContextFilePath();
        if (!target.empty()) {
            dir = resolveFullPathKeepLink(target).parent_path();
        }
    }
    if (!dir.empty()) {
        dir = stripTrailingSeparators(resolveFullPath(dir));
    }
    return dir;
}

std::string ExplorerWindow::buildPinnedHudText() {
    return activeViewMode().buildPinnedHudText(*this);
}

void ExplorerWindow::handleExternalFolderChange() {
    activeViewMode().onExternalFolderChange(*this);
}

void ExplorerWindow::handleDisplayChanged() {
    activeViewMode().onDisplayChanged(*this);
}

void ExplorerWindow::updateWindowTitle(const std::filesystem::path& filePath) {
    std::string title = "epsydo";
    if (thumbnailMode) {
        const std::filesystem::path folder = activeFolderPath();
        const std::filesystem::path& titleTarget = !folder.empty() ? folder : filePath;
        if (!titleTarget.empty()) {
            const std::string name = nav.folderDisplayName(titleTarget);
            if (!name.empty()) title = name;
        }
    } else if (!filePath.empty()) {
        const std::string filename = utf8FromPath(resolveFullPathKeepLink(filePath).filename());
        if (!filename.empty()) title = filename;
    }
    currentTitle = std::move(title);
    windowHost.setTitle(currentTitle);
    if (thumbnailMode) {
        windowHost.setWindowIconForPath(activeFolderPath(), /*isDirectory=*/true);
    } else {
        windowHost.setWindowIconForPath(filePath, /*isDirectory=*/false);
    }
    if (metadataWindow.isOpen()) {
        refreshMetadataWindow();
    }
}

void ExplorerWindow::refreshSystemTheme() {
    theme = Theme::fromSystem();
    renderer.applyBackgroundClearColors();
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::buildMetadataTitleAndText(std::string& outTitle, std::string& outText) const {
    const std::filesystem::path targetPath = activeContextFilePath();
    const int knownW = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageWidth : 0;
    const int knownH = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageHeight : 0;
    outText = formatImageMetadataReport(targetPath, knownW, knownH);
    outTitle = "Image Info";
    if (!targetPath.empty()) {
        const std::string fname = utf8FromPath(resolveFullPath(targetPath).filename());
        if (!fname.empty()) outTitle = fname + " - Metadata";
    }
}

void ExplorerWindow::refreshMetadataWindow() {
    if (!metadataWindow.isOpen()) return;
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    int iconLayer = -1;
    if (runtime != nullptr) {
        const std::filesystem::path targetPath = activeContextFilePath();
        if (!targetPath.empty()) {
            runtime->gfx.ensureUiInitialized(currentDpiScale());
            std::error_code ec;
            const bool isDir = std::filesystem::is_directory(targetPath, ec) && !ec;
            iconLayer = runtime->navStore.getOrLoadPathIconLayer(runtime->gfx, targetPath, isDir);
        }
    }
    metadataWindow.update(title, text, iconLayer);
}

void ExplorerWindow::openMetadataWindow() {
    if (runtime == nullptr) return;
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    int iconLayer = -1;
    const std::filesystem::path targetPath = activeContextFilePath();
    if (!targetPath.empty()) {
        runtime->gfx.ensureUiInitialized(currentDpiScale());
        std::error_code ec;
        const bool isDir = std::filesystem::is_directory(targetPath, ec) && !ec;
        iconLayer = runtime->navStore.getOrLoadPathIconLayer(runtime->gfx, targetPath, isDir);
    }
    const MonitorBounds mon = monitorForWindow(activeWindow());
    metadataWindow.open(runtime->gfx, mon, title, text, [this]() {
        if (!destroyed && shown) {
            windowHost.focusSlot(surface.activeSlot);
        }
    }, iconLayer);
    resetCursorIdle(true);
}

void ExplorerWindow::closeMetadataWindow() {
    if (!metadataWindow.isOpen()) return;
    metadataWindow.close(/*invokeOnClosed=*/false);
    if (!destroyed && shown) {
        windowHost.focusSlot(surface.activeSlot);
    }
}

void ExplorerWindow::toggleMetadataWindow() {
    if (metadataWindow.isOpen()) {
        closeMetadataWindow();
        log("Metadata window: closed");
    } else {
        openMetadataWindow();
        log("Metadata window: opened");
    }
}

void ExplorerWindow::destroy() {
    if (destroyed) return;
    destroyed = true;
    log("Shutdown started");
    thumbGrid.stopVideoPreview();
    modals.shutdown();
    overlays.contextMenu.close();
    filters.cancelAsyncJob();
    metadataWindow.close(/*invokeOnClosed=*/false);
    // Hide the viewer immediately so quitting feels instant and never triggers "Not Responding"
    // while background thumbnail/prefetch workers finish any in-flight decode.
    windowHost.hideAllSlots();
    // Signal all background workers to stop in parallel before joining any of them.
    folderWatcher.requestStop();
    folderIndex.requestStop();
    prefetcher.requestStop();
    thumbCache.requestStop();
    if (runtime != nullptr) runtime->mediaArt.cancelWindow(windowId);
    folderWatcher.stop();
    folderIndex.stop();
    prefetcher.stop();
    thumbCache.stop();
    if (surface.engine != nullptr) {
        surface.flushAndWait();
        thumbArray.destroy(surface.engine, surface.scene);
        imageQuad.destroy(surface.engine, surface.scene);
    }
    surface.destroy();
    windowHost.detachAndDestroy();
    log("Window closed cleanly");
}
