#include "explorer/explorer_window.hpp"
#include "media/metadata.hpp"
#include "explorer/view_mode/empty_folder_view_mode.hpp"
#include "explorer/view_mode/explorer_view_mode.hpp"
#include "explorer/view_mode/image_view_mode.hpp"

#include <filament/Engine.h>
#include <filament/Scene.h>
#include <utils/EntityManager.h>

#include <GLFW/glfw3.h>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>

// =============================================================================
// Explorer UI control tree, hit-testing & rendering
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
    controls.gridArea = controls.bodySplit->emplaceChild<UiControl>();
    auto gridDock = std::make_unique<DockLayout>(*controls.gridArea);
    DockLayout* gDock = gridDock.get();
    controls.gridArea->setLayoutManager(std::move(gridDock));
    controls.gridScrollbar = controls.gridArea->emplaceChild<UiScrollbar>();
    gDock->setDock(controls.gridScrollbar, UiDock::Fill);
}

ExplorerHitResult ExplorerWindow::hitTestUi(const float px, const float py) const {
    if (!explorerChromeVisible) {
        if (const UiScrollbarPart part = controls.gridScrollbar->hitTestPart(px, py); part != UiScrollbarPart::None) {
            return {ExplorerActionId::GridScrollbar, -1, 0, part};
        }
        if (gridRect().contains(px, py)) {
            return {ExplorerActionId::GridArea, -1, 0};
        }
        return {};
    }

    if (const UiTabBarHit tabHit = controls.tabBar->hitTestPart(px, py); tabHit.kind != UiTabBarHit::Kind::None) {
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

    if (const UiAddressBarHit addrHit = controls.addressBar->hitTestPart(px, py); addrHit.part != UiAddressBarPart::None) {
        switch (addrHit.part) {
            case UiAddressBarPart::Back: return {ExplorerActionId::NavBack, -1, 0};
            case UiAddressBarPart::Forward: return {ExplorerActionId::NavForward, -1, 0};
            case UiAddressBarPart::Up: return {ExplorerActionId::NavUp, -1, 0};
            case UiAddressBarPart::Refresh: return {ExplorerActionId::NavRefresh, -1, 0};
            case UiAddressBarPart::Breadcrumb: return {ExplorerActionId::BreadcrumbClick, addrHit.breadcrumbIndex, 0};
            case UiAddressBarPart::SearchClear: return {ExplorerActionId::SearchClear, -1, 0};
            case UiAddressBarPart::SearchBox: return {ExplorerActionId::SearchBoxClick, -1, 0};
            case UiAddressBarPart::None: break;
        }
    }

    if (const int btnIdx = controls.commandToolbar->hitTestButton(px, py); btnIdx >= 0) {
        return {static_cast<ExplorerActionId>(controls.commandToolbar->buttons[static_cast<size_t>(btnIdx)].actionId),
                btnIdx, 0};
    }

    if (controls.bodySplit->hitTestSplitter(px, py)) {
        return {ExplorerActionId::NavSplitter, -1, 0};
    }

    if (const UiScrollbarPart part = controls.gridScrollbar->hitTestPart(px, py); part != UiScrollbarPart::None) {
        return {ExplorerActionId::GridScrollbar, -1, 0, part};
    }

    if (const UiTreeHit treeHit = controls.navTree->hitTestPart(px, py); treeHit.kind != UiTreeHit::Kind::None) {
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

    if (const UiStatusBarPart sbPart = controls.statusBar->hitTestPart(px, py); sbPart != UiStatusBarPart::None) {
        return {sbPart == UiStatusBarPart::Minus ? ExplorerActionId::CmdThumbSmaller : ExplorerActionId::CmdThumbLarger, -1, 0};
    }
    if (gridRect().contains(px, py)) return {ExplorerActionId::GridArea, -1, 0};
    return {};
}

platform::ChromeHit ExplorerWindow::hitTestChrome(const float px, const float py) const {
    int fbW = active().viewportWidth;
    int fbH = active().viewportHeight;
    if (fbW <= 0 || fbH <= 0) {
        windowHost.getClientSize(activeSlot, fbW, fbH);
    }
    const float dpi = std::clamp(currentDpiScale(), 1.0f, 3.0f);
    const bool isCaption = explorerChromeVisible &&
            (hitTestUi(px, py).action == ExplorerActionId::CaptionDrag);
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
        tv = {};
        tv.maximized = explorerMaximized;
        tv.hoveredTabIndex = (explorerHoveredHit.action == ExplorerActionId::TabSelect) ? explorerHoveredHit.index : -1;
        tv.hoveredCloseTabIndex = (explorerHoveredHit.action == ExplorerActionId::TabClose) ? explorerHoveredHit.index : -1;
        tv.newTabHovered = (explorerHoveredHit.action == ExplorerActionId::TabNew);
        tv.minHovered = (explorerHoveredHit.action == ExplorerActionId::CaptionMinimize);
        tv.minPressed = (explorerPressedHit.action == ExplorerActionId::CaptionMinimize);
        tv.maxHovered = (explorerHoveredHit.action == ExplorerActionId::CaptionMaximize);
        tv.maxPressed = (explorerPressedHit.action == ExplorerActionId::CaptionMaximize);
        tv.closeHovered = (explorerHoveredHit.action == ExplorerActionId::CaptionClose);
        tv.closePressed = (explorerPressedHit.action == ExplorerActionId::CaptionClose);
        tv.draggingTabIndex = tabDragging ? static_cast<int>(tabDragIndex) : -1;
        tv.draggingTabOffsetX = tabDragging ? tabDragOffsetX : 0.0f;

        controls.addressBar->hoveredButton = UiAddressBarPart::None;
        if (explorerHoveredHit.action == ExplorerActionId::NavBack) controls.addressBar->hoveredButton = UiAddressBarPart::Back;
        else if (explorerHoveredHit.action == ExplorerActionId::NavForward) controls.addressBar->hoveredButton = UiAddressBarPart::Forward;
        else if (explorerHoveredHit.action == ExplorerActionId::NavUp) controls.addressBar->hoveredButton = UiAddressBarPart::Up;
        else if (explorerHoveredHit.action == ExplorerActionId::NavRefresh) controls.addressBar->hoveredButton = UiAddressBarPart::Refresh;

        controls.addressBar->breadcrumbBar->hoveredSegmentIndex =
                (explorerHoveredHit.action == ExplorerActionId::BreadcrumbClick) ? explorerHoveredHit.index : -1;
        controls.addressBar->searchBox->view.clearHovered =
                (explorerHoveredHit.action == ExplorerActionId::SearchClear);

        controls.commandToolbar->hoveredIndex = -1;
        if (explorerHoveredHit.index >= 0 &&
            static_cast<size_t>(explorerHoveredHit.index) < controls.commandToolbar->buttons.size() &&
            controls.commandToolbar->buttons[static_cast<size_t>(explorerHoveredHit.index)].actionId ==
                    static_cast<int>(explorerHoveredHit.action)) {
            controls.commandToolbar->hoveredIndex = explorerHoveredHit.index;
        }

        controls.navTree->hoveredRowIndex =
                (explorerHoveredHit.action == ExplorerActionId::NavTreeActivate ||
                 explorerHoveredHit.action == ExplorerActionId::NavTreeToggleExpand)
                ? explorerHoveredHit.index : -1;
        controls.navTree->scrollbar.dragging = navScrollbarDragging;
        controls.navTree->scrollbar.hoveredPart = (explorerHoveredHit.action == ExplorerActionId::NavScrollbar)
                ? explorerHoveredHit.scrollbarPart : UiScrollbarPart::None;

        controls.statusBar->minusHovered = (explorerHoveredHit.action == ExplorerActionId::CmdThumbSmaller);
        controls.statusBar->plusHovered = (explorerHoveredHit.action == ExplorerActionId::CmdThumbLarger);
    }

    controls.gridScrollbar->dragging = gridScrollbarDragging;
    controls.gridScrollbar->hoveredPart = (explorerHoveredHit.action == ExplorerActionId::GridScrollbar)
            ? explorerHoveredHit.scrollbarPart : UiScrollbarPart::None;

    rootControl.render(mb, rctx);

    drawExplorerTileOverlays(
            mb, font, theme, dpi, gridRect(), thumbLayout.cellSize,
            thumbCaptionsVisible, thumbSelection.size(),
            currentVisibleCaptions, currentVisibleTvOverlays, currentSelectedTiles);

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
    if (windowHost.isMetadataWindowOpen()) {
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
    if (!windowHost.isMetadataWindowOpen()) return;
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    windowHost.updateMetadataWindow(title, text);
}

void ExplorerWindow::openMetadataWindow() {
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    windowHost.openMetadataWindow(toPlatformRect(mon), title, text);
}

void ExplorerWindow::closeMetadataWindow() {
    windowHost.closeMetadataWindow(activeSlot);
}

void ExplorerWindow::toggleMetadataWindow() {
    if (windowHost.isMetadataWindowOpen()) {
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
    windowHost.closeMetadataWindow(-1);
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
    if (engine != nullptr) {
        engine->flushAndWait();
        uiMesh.destroy(engine, scene);
        if (uiMaterialInstance != nullptr) {
            engine->destroy(uiMaterialInstance);
            uiMaterialInstance = nullptr;
        }
        boundUiFontDpiKey = 0;
        boundUiFontTexture = nullptr;
        boundUiFontGen = 0;
        hudOverlay.destroy(engine, scene);
        starMesh.destroy(engine, scene);
        if (starMaterialInstance != nullptr) {
            engine->destroy(starMaterialInstance);
            starMaterialInstance = nullptr;
        }
        thumbGridMesh.destroy(engine, scene);
        if (thumbArrayTexture != nullptr) {
            engine->destroy(thumbArrayTexture);
            thumbArrayTexture = nullptr;
        }
        if (thumbMaterialInstance != nullptr) {
            engine->destroy(thumbMaterialInstance);
            thumbMaterialInstance = nullptr;
        }
        if (quadInScene && scene != nullptr) {
            scene->remove(quadEntity);
            quadInScene = false;
        }
        if (quadEntity) {
            engine->destroy(quadEntity);
            utils::EntityManager::get().destroy(quadEntity);
            quadEntity = {};
        }
        if (imageTexture != nullptr) {
            engine->destroy(imageTexture);
            imageTexture = nullptr;
        }
        if (materialInstance != nullptr) {
            engine->destroy(materialInstance);
            materialInstance = nullptr;
        }
        if (vertexBuffer != nullptr) {
            engine->destroy(vertexBuffer);
            vertexBuffer = nullptr;
        }
        if (indexBuffer != nullptr) {
            engine->destroy(indexBuffer);
            indexBuffer = nullptr;
        }
        for (WindowSlot& slot : slots) {
            if (slot.view != nullptr) {
                engine->destroy(slot.view);
                slot.view = nullptr;
            }
            if (slot.renderer != nullptr) {
                engine->destroy(slot.renderer);
                slot.renderer = nullptr;
            }
            if (slot.swapChain != nullptr) {
                engine->destroy(slot.swapChain);
                slot.swapChain = nullptr;
            }
        }
        if (cameraEntity) {
            engine->destroyCameraComponent(cameraEntity);
            utils::EntityManager::get().destroy(cameraEntity);
            cameraEntity = {};
            camera = nullptr;
        }
        if (scene != nullptr) {
            engine->destroy(scene);
            scene = nullptr;
        }
        engine = nullptr;
    }
    for (WindowSlot& slot : slots) {
        if (slot.window != nullptr) {
            glfwDestroyWindow(slot.window);
            slot.window = nullptr;
        }
    }
    windowHost.detachAndDestroy();
    log("Window closed cleanly");
}
