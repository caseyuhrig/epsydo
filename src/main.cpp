// epsydo: a minimal Vulkan image viewer built on Filament and GLFW.
//
// Usage:
//   epsydo.exe <path/to/image-or-folder>
//   epsydo.exe install
//   epsydo.exe uninstall
//
// Controls:
//   Drag window background with LMB  Move window (normal & thumbnail modes)
//   Drag window edges/corners        Resize window (normal & thumbnail modes)
//   Right-click                      Context menu (File, Delete, Favorites, Thumbnails, View Size, Sort, Quit)
//   Drag-and-drop image file         Load image (auto-sizes to 80% & centers window)
//   Right / Left arrow               Next / previous image (or move selection in Thumbnail View)
//   Up / Down / PgUp / PgDn / Wheel  Navigate & scroll in Thumbnail View
//   I                                Toggle Image Metadata window
//   D                                Delete image to Recycle Bin
//   Space                            Toggle favorite on active/selected image (~/.epsydo/favorites.txt)
//   [ / ]                            Previous / next favorite in current folder
//   M                                Move all favorites in current folder to a chosen folder
//   T                                Toggle between Image View and Thumbnail View
//   B                                Toggle solid black / transparent background (Image View)
//   S                                Cycle sort order (Last Modified / Name)
//   Enter / Double-click             Open selected thumbnail or subfolder
//   Backspace / Mouse Back / Alt+Up  Go up one folder (Thumbnail View)
//   Alt+Enter / F11                  Cycle view size (80% fit -> Fullscreen -> Actual size)
//   Esc                              Quit (Image View) / return to Image View (Thumbnail View)

#include "explorer/app_types.hpp"
#include "ui/theme.hpp"
#include "explorer/explorer_ui.hpp"
#include "ui/filament_helpers.hpp"
#include "core/folder_index.hpp"
#include "media/image_io.hpp"
#include "core/install.hpp"
#include "core/logging.hpp"
#include "platform/platform.hpp"
#include "core/settings.hpp"
#include "explorer/shared_runtime.hpp"
#include "explorer/explorer_window.hpp"

#include <filament/Camera.h>
#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/RenderableManager.h>
#include <filament/Renderer.h>
#include <filament/Scene.h>
#include <filament/SwapChain.h>
#include <filament/TextureSampler.h>
#include <filament/TransformManager.h>
#include <filament/VertexBuffer.h>
#include <filament/View.h>
#include <math/vec3.h>
#include <utils/EntityManager.h>
#include <utils/Panic.h>

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using filament::math::float3;

void onGlfwError(const int code, const char* description) {
    app_log::logError("GLFW error " + std::to_string(code) + ": " + (description != nullptr ? description : "<null>"));
}

void onFilamentPanic(void*, const utils::Panic& panic) {
    app_log::reportFatalException(panic.what(), "Filament Panic");
    std::_Exit(1);
}

struct CommandLineOptions {
    bool install = false;
    bool uninstall = false;
    std::filesystem::path imagePath;
};

struct StartupTarget {
    bool isDirectory = false;
    bool launchedIntoExplorer = false;
    std::filesystem::path path;
    LoadedImage image;
    std::vector<std::filesystem::path> folderDirs;
    std::vector<std::filesystem::path> folderAllFiles;
};

CommandLineOptions parseCommandLine(const int argc, char** argv) {
    CommandLineOptions options;
    const std::vector<std::string> args = platform::commandLineArgs(argc, argv);
    for (const std::string& arg : args) {
        if (arg == "install") {
            options.install = true;
        } else if (arg == "uninstall") {
            options.uninstall = true;
        } else if (options.imagePath.empty()) {
            // Windows Explorer expands "%V" / "%1" on a drive root as "C:\", whose \" is parsed as a
            // trailing quote ("C:\"") by CommandLineToArgvW; restore it cleanly to "C:\".
            std::string cleaned = arg;
            while (!cleaned.empty() && cleaned.back() == '"') cleaned.pop_back();
            if (cleaned.size() == 2 && cleaned[1] == ':') cleaned.push_back('\\');
            options.imagePath = pathFromUtf8(cleaned);
        }
    }
    return options;
}

bool tryFindDockTarget(
        ExplorerWindow& dragging,
        const int screenX, const int screenY,
        WindowId& outTargetId,
        int& outClientX, int& outClientY) {
    outTargetId = INVALID_WINDOW_ID;
    if (!dragging.thumbnailMode || dragging.explorerTabs.size() != 1 ||
        dragging.shared == nullptr || dragging.shared->windows.size() <= 1) {
        return false;
    }

    // Hysteresis: right after tearing a tab off its source window, require the pointer to leave
    // that source window's tab strip once before allowing it to snap right back into the same window.
    if (!dragging.tearOffLeftSourceTabBar && dragging.tearOffSourceWindowId != INVALID_WINDOW_ID) {
        ExplorerWindow* src = dragging.shared->findWindow(dragging.tearOffSourceWindowId);
        if (src == nullptr) {
            dragging.tearOffSourceWindowId = INVALID_WINDOW_ID;
            dragging.tearOffLeftSourceTabBar = true;
        } else {
            int sx = 0, sy = 0;
            if (!src->windowHost.screenToClient(src->activeSlot, screenX, screenY, sx, sy)) {
                dragging.tearOffLeftSourceTabBar = true;
            } else {
                const float dpi = std::max(1.0f, src->explorerRegions.dpiScale);
                const UiRect& tb = src->controls.tabBar.bounds();
                const bool stillNearSrcBar = tb.valid() &&
                        sx >= tb.x0 - std::round(14.0f * dpi) &&
                        sx <= tb.x1 + std::round(14.0f * dpi) &&
                        sy >= tb.y0 - std::round(14.0f * dpi) &&
                        sy <= tb.y1 + std::round(18.0f * dpi);
                if (!stillNearSrcBar) {
                    dragging.tearOffLeftSourceTabBar = true;
                }
            }
        }
    }

    std::vector<ExplorerWindow*> candApps;
    std::vector<const platform::WindowHost*> candHosts;
    candApps.reserve(dragging.shared->windows.size());
    candHosts.reserve(dragging.shared->windows.size());
    for (const auto& wp : dragging.shared->windows) {
        if (!wp || wp.get() == &dragging || wp->closeRequested || !wp->shown) continue;
        if (!wp->thumbnailMode || !wp->explorerChromeVisible || wp->modals.isActive()) continue;
        if (!wp->controls.tabBar.bounds().valid()) continue;
        candApps.push_back(wp.get());
        candHosts.push_back(&wp->windowHost);
    }
    if (candHosts.empty()) return false;

    const int topIdx = platform::WindowHost::findTopmostHostAtPoint(
            candHosts, &dragging.windowHost, screenX, screenY);
    if (topIdx < 0 || static_cast<size_t>(topIdx) >= candApps.size()) return false;

    ExplorerWindow* target = candApps[static_cast<size_t>(topIdx)];
    if (target->windowId == dragging.tearOffSourceWindowId && !dragging.tearOffLeftSourceTabBar) {
        return false;
    }

    int tx = 0, ty = 0;
    if (!target->windowHost.screenToClient(target->activeSlot, screenX, screenY, tx, ty)) {
        return false;
    }
    const float dpi = std::max(1.0f, target->explorerRegions.dpiScale);
    const UiRect& tb = target->controls.tabBar.bounds();
    const float rightLimit = target->controls.tabBar.btnMinimize.valid()
            ? target->controls.tabBar.btnMinimize.x0
            : tb.x1;
    const bool inTabDropBox =
            tx >= tb.x0 && tx <= rightLimit &&
            ty >= tb.y0 - std::round(4.0f * dpi) &&
            ty <= tb.y1 + std::round(8.0f * dpi);
    if (!inTabDropBox) return false;

    outTargetId = target->windowId;
    outClientX = tx;
    outClientY = ty;
    return true;
}

void dockWindowIntoTarget(SharedRuntime& shared, PendingDock&& req) {
    ExplorerWindow* src = shared.findWindow(req.sourceId);
    ExplorerWindow* target = shared.findWindow(req.targetId);
    if (src == nullptr || target == nullptr || src == target) return;
    if (!src->thumbnailMode || !target->thumbnailMode || src->explorerTabs.size() != 1) return;

    src->nav.syncActiveTabState(src->activeFolderPath());
    target->nav.syncActiveTabState(target->activeFolderPath());

    // Find the exact tab insertion index based on the cursor's X position in the target tab bar.
    size_t insertIdx = target->explorerTabs.size();
    const auto& targetTabRects = target->controls.tabBar.tabRects;
    for (size_t i = 0; i < targetTabRects.size() && i < target->explorerTabs.size(); i++) {
        const UiRect& tr = targetTabRects[i];
        if (static_cast<float>(req.targetClientX) < (tr.x0 + tr.x1) * 0.5f) {
            insertIdx = i;
            break;
        }
    }

    const ExplorerTab movingTab = src->explorerTabs[0];
    target->explorerTabs.insert(
            target->explorerTabs.begin() + static_cast<std::ptrdiff_t>(insertIdx),
            movingTab);
    target->activeTabIndex = insertIdx;
    target->filters.clearAll(/*refresh=*/false);
    target->nav.applyFolderSettings(movingTab.directory);

    // 0ms GPU thumbnail transfer from the docked window straight into the target window!
    bool transferredGpu = false;
    if (src->thumbArrayTexture != nullptr &&
        src->thumbMaterialInstance != nullptr && target->thumbMaterialInstance != nullptr) {
        std::swap(target->thumbArrayTexture, src->thumbArrayTexture);
        const filament::TextureSampler sampler = thumbArraySampler();
        target->thumbMaterialInstance->setParameter("thumbs", target->thumbArrayTexture, sampler);
        if (src->thumbArrayTexture != nullptr) {
            src->thumbMaterialInstance->setParameter("thumbs", src->thumbArrayTexture, sampler);
        } else {
            src->thumbGridMesh.hide(src->scene);
        }

        target->thumbFolderGen++;
        target->thumbFiles = std::move(src->thumbFiles);
        target->thumbFilenamesUtf8 = std::move(src->thumbFilenamesUtf8);
        target->thumbMediaOverlays = std::move(src->thumbMediaOverlays);
        target->thumbAspectRatios = std::move(src->thumbAspectRatios);
        target->thumbDirCount = src->thumbDirCount;
        target->thumbSelected = src->thumbSelected;
        target->thumbSelection = src->thumbSelection;
        target->thumbScrollY = src->thumbScrollY;
        target->thumbGpuSlots = src->thumbGpuSlots;
        for (auto& gs : target->thumbGpuSlots) {
            if (gs.occupied) gs.folderGeneration = target->thumbFolderGen;
        }
        target->thumbFileToSlot = std::move(src->thumbFileToSlot);
        target->thumbFailedIndices = std::move(src->thumbFailedIndices);
        target->thumbLruTick = src->thumbLruTick;

        target->filters.searchInput = std::move(src->filters.searchInput);
        target->filters.searchFocused = false;
        target->filters.searchDragSelecting = false;
        target->filters.searchInput.clearSelectionTo(target->filters.searchInput.text.size());
        target->filters.favoritesOnly = src->filters.favoritesOnly;
        target->filters.filterType = src->filters.filterType;
        target->filters.filterOrient = src->filters.filterOrient;
        target->filters.filterColor = src->filters.filterColor;
        target->filters.similarReviewActive = src->filters.similarReviewActive;
        target->filters.similarGroupedPaths = std::move(src->filters.similarGroupedPaths);
        target->filters.similarGroupCount = src->filters.similarGroupCount;

        if (target->thumbMediaOverlays.size() != target->thumbFiles.size()) {
            target->filters.populateThumbMediaOverlays();
        }
        if (target->thumbAspectRatios.size() != target->thumbFiles.size()) {
            target->thumbGrid.populateAspectRatios(/*probeUncachedImages=*/target->thumbGalleryMode);
        } else {
            target->thumbAspectGen++;
            target->cachedGalleryValid = false;
        }

        src->thumbGpuSlots = {};
        src->thumbFileToSlot.clear();
        src->thumbFailedIndices.clear();
        src->thumbAspectRatios.clear();
        src->thumbMediaOverlays.clear();
        transferredGpu = true;
    }

    target->pendingAsyncTabReload = false;
    target->thumbGrid.ensureResourcesInitialized();
    target->folderIndex.setDirectory(movingTab.directory);
    target->folderWatcher.watch(movingTab.directory);
    if (!transferredGpu) {
        target->filters.syncThumbFilesFromFolderIndex(
                movingTab.selectedPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(movingTab.selectedPath),
                0);
        target->thumbScrollY = movingTab.scrollY;
    }
    target->thumbCache.setFolder(target->thumbFolderGen, target->thumbFiles);
    target->nav.scheduleMediaArtForCurrentFolder();
    target->thumbGridDirty = true;
    target->starDirty = true;
    target->uiDirty = true;
    target->updateWindowTitle(movingTab.directory);

    // Hide the merged source window immediately and mark it to close cleanly this tick.
    src->tearOffDragActive = false;
    src->tabDragging = false;
    src->windowHost.setMouseCapture(src->activeSlot, false);
    src->windowHost.hideAllSlots();
    src->closeRequested = true;

    // Bring target window to front and present the newly snapped-in tab atomically.
    target->windowHost.focusSlot(target->activeSlot);
    target->explorerFocused = true;
    const int fbW = target->active().viewportWidth;
    const int fbH = target->active().viewportHeight;
    target->renderer.updateSlotLayout(target->active(), fbW, fbH);
    target->renderer.renderSlot(target->active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);

    // If the user is still holding the mouse button down, seamlessly continue dragging the tab
    // inside the target tab bar so they can slide it left/right or pull it right back out!
    if (req.continueDragging && platform::isPrimaryMouseButtonDown() &&
        insertIdx < target->controls.tabBar.tabRects.size()) {
        const UiRect& tabR = target->controls.tabBar.tabRects[insertIdx];
        int anchorX = req.targetClientX;
        int anchorY = req.targetClientY;
        int screenX = 0, screenY = 0;
        if (platform::cursorScreenPos(screenX, screenY)) {
            target->windowHost.screenToClient(target->activeSlot, screenX, screenY, anchorX, anchorY);
        }
        target->tabDragging = true;
        target->tabDragIndex = insertIdx;
        target->tabDragStartX = static_cast<float>(anchorX);
        target->tabDragStartY = static_cast<float>(anchorY);
        target->tabDragGrabOffsetX = std::clamp(
                static_cast<float>(anchorX) - tabR.x0, 16.0f, 180.0f);
        target->tabDragOffsetX = 0.0f;
        target->tabDragDetachThresholdDip = 28.0f;
        target->windowHost.setMouseCapture(target->activeSlot, true);
    }
    log("Docked window into target tab bar at index " + std::to_string(insertIdx));
}

std::unique_ptr<ExplorerWindow> createWindowApp(
        SharedRuntime& shared,
        const WindowRect& initialRect,
        const AppSettings& savedSettings,
        const bool launchedIntoExplorer) {
    auto appPtr = std::make_unique<ExplorerWindow>();
    ExplorerWindow& app = *appPtr;
    app.windowId = shared.allocateWindowId();
    app.shared = &shared;
    app.engine = shared.engine;
    app.slots[0].index = 0;
    app.slots[1].index = 1;

    app.thumbLayout.cellSize = std::clamp(savedSettings.thumbCellSize, 96, 512);
    app.folderIndex.setSortOrder(
            savedSettings.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified,
            std::nullopt,
            savedSettings.sortAscending);
    app.viewSizeMode = (savedSettings.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
            : (savedSettings.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
    app.blackBackground = savedSettings.blackBackground;
    app.slideshow.setIntervalMs(savedSettings.slideshowIntervalMs);
    app.slideshow.setShuffle(savedSettings.slideshowShuffle);
    app.hudOverlay.setPinned(savedSettings.hudPinned);
    app.explorerChromeVisible = savedSettings.explorerChromeVisible;
    app.thumbCaptionsVisible = savedSettings.thumbCaptionsVisible;
    app.thumbGalleryMode = savedSettings.thumbGalleryMode;
    app.useMoviePosters = savedSettings.useMoviePosters;
    app.onlineMediaArt = savedSettings.onlineMediaArt;
    app.thumbCache.setUseMoviePosters(app.useMoviePosters);
    app.thumbCache.setOnlineMediaArt(app.onlineMediaArt);
    app.navPaneWidthDip = std::clamp(savedSettings.navPaneWidthDip, 140, 520);
    app.launchedIntoExplorer = launchedIntoExplorer;
    app.explorerTheme = Theme::fromSystem();

    platform::WindowHostCallbacks hostCallbacks;
    hostCallbacks.isMonitorBackdropActive = [&app]() { return app.useMonitorBackdropWindow(); };
    hostCallbacks.isThumbnailMode = [&app]() { return app.thumbnailMode; };
    hostCallbacks.isImageZoomed = [&app]() { return app.isImageZoomed(); };
    hostCallbacks.isTransferInProgress = [&app]() { return app.modals.isTransferInProgress(); };
    hostCallbacks.hitTestOverlayClient = [&app](const int x, const int y) {
        return app.overlays.wantsClientHitTest(app, x, y);
    };
    hostCallbacks.hitTestExplorerChrome = [&app](const int x, const int y) {
        return hitTestExplorerWindowChrome(app.explorerRegions, app.explorerState,
                static_cast<float>(x), static_cast<float>(y));
    };
    hostCallbacks.onNonClientMouseDown = [&app]() {
        if (app.overlays.contextMenu.isOpen()) {
            app.modals.closeContextMenu();
            app.renderer.renderSlot(app.active(), /*waitForPresent=*/false);
        }
    };
    hostCallbacks.onCloseRequested = [&app]() { app.closeRequested = true; };
    hostCallbacks.onContextMenuRequested = [&app](const int sx, const int sy) {
        if (app.modals.isActive()) return;
        app.commands.enqueue(WindowCommand::contextMenu(sx, sy));
    };
    hostCallbacks.onParentFolderRequested = [&app]() {
        app.commands.enqueue(app.thumbnailMode ? WindowCommandKind::NavBack : WindowCommandKind::ParentFolder);
    };
    hostCallbacks.onForwardNavRequested = [&app]() { app.commands.enqueue(WindowCommandKind::NavForward); };
    hostCallbacks.onNeedRender = [&app]() { app.needsRender = true; };
    hostCallbacks.onDisplayChanged = [&app]() { app.commands.enqueue(WindowCommandKind::DisplayChanged); };
    hostCallbacks.onThemeChanged = [&app]() { app.commands.enqueue(WindowCommandKind::ThemeChanged); };
    hostCallbacks.onFocusChanged = [&app](const bool focused) {
        app.explorerFocused = focused;
        if (focused) {
            app.favorites.pollExternalChange(/*force=*/true);
        } else {
            app.pendingDoubleClickOpen = false;
            app.modals.closeDropdown();
            app.modals.closeContextMenu();
        }
        app.uiDirty = true;
        app.needsRender = true;
    };
    hostCallbacks.onCaptionDoubleClick = [&app]() { app.commands.enqueue(WindowCommandKind::ToggleMaximize); };
    hostCallbacks.onLiveResizeTick = [&app](const bool isFinal) {
        if (app.suppressResizeRender || !app.shown) return;
        int curW = 0, curH = 0;
        app.windowHost.getClientSize(app.activeSlot, curW, curH);
        if (curW <= 0 || curH <= 0) return;
        const bool sizeChanged = (curW != app.lastPresentedWidth || curH != app.lastPresentedHeight);
        if (app.resizePendingPresent || sizeChanged || (isFinal && app.needsRender)) {
            app.renderer.renderSlot(app.active(), /*waitForPresent=*/isFinal);
        }
        // If a 1-tab window was dragged by its empty titlebar and dropped onto another window's
        // tab strip, snap it in as a tab!
        if (isFinal && app.thumbnailMode && app.explorerTabs.size() == 1 &&
            app.shared != nullptr && app.shared->windows.size() > 1) {
            int cx = 0, cy = 0;
            WindowId targetId = INVALID_WINDOW_ID;
            int tx = 0, ty = 0;
            if (platform::cursorScreenPos(cx, cy) &&
                tryFindDockTarget(app, cx, cy, targetId, tx, ty)) {
                app.shared->pendingDock = PendingDock{app.windowId, targetId, tx, ty, /*continueDragging=*/false};
            }
        }
    };
    app.windowHost.initOwner(initialRect, std::move(hostCallbacks));

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_FALSE);

    for (WindowSlot& slot : app.slots) {
        slot.window = glfwCreateWindow(initialRect.width, initialRect.height, "epsydo", nullptr, nullptr);
        if (slot.window == nullptr) {
            app.destroy();
            throw std::runtime_error("Window could not be created");
        }
        glfwSetWindowPos(slot.window, initialRect.x, initialRect.y);
        glfwSetWindowSizeLimits(slot.window, MIN_WINDOW_SIZE, MIN_WINDOW_SIZE, GLFW_DONT_CARE, GLFW_DONT_CARE);
        glfwSetWindowUserPointer(slot.window, &app);
        attachViewerGlfwCallbacks(slot.window);
        app.windowHost.attachSlot(slot.index, slot.window);
    }

    app.scene = app.engine->createScene();
    app.cameraEntity = utils::EntityManager::get().create();
    app.camera = app.engine->createCamera(app.cameraEntity);
    app.camera->setProjection(filament::Camera::Projection::ORTHO, -1.0, 1.0, -1.0, 1.0, -1.0, 1.0);

    filament::Renderer::ClearOptions clear;
    clear.clearColor = {CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f};
    clear.clear = true;

    filament::Renderer::DisplayInfo displayInfo;
    displayInfo.refreshRate = 0.0f;  // Let Vulkan FIFO handle VSync; don't drop live resize frames.

    for (WindowSlot& slot : app.slots) {
        // Only create the active slot's SwapChain up front; the hidden standby slot creates its
        // SwapChain lazily in renderer.renderSlot() at its exact target dimensions without an extra destroy/flush.
        if (slot.index == app.activeSlot) {
            slot.swapChain = app.engine->createSwapChain(app.windowHost.nativeSwapChainHandle(slot.window));
            app.windowHost.getClientSize(slot.index, slot.swapChainWidth, slot.swapChainHeight);
        }
        slot.renderer = app.engine->createRenderer();
        slot.renderer->setDisplayInfo(displayInfo);
        slot.renderer->setClearOptions(clear);
        slot.view = app.engine->createView();
        slot.view->setScene(app.scene);
        slot.view->setCamera(app.camera);
        slot.view->setPostProcessingEnabled(false);
        slot.view->setShadowingEnabled(false);
    }

    app.materialInstance = shared.imageMaterial->createInstance();
    app.materialInstance->setParameter("background", float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});

    std::vector<QuadVertex> vertices = {
            {-1.0f,  1.0f, 0.0f, 0.0f, 0.0f},
            { 1.0f,  1.0f, 0.0f, 1.0f, 0.0f},
            { 1.0f, -1.0f, 0.0f, 1.0f, 1.0f},
            {-1.0f, -1.0f, 0.0f, 0.0f, 1.0f},
            { 0.0f,  0.0f, 0.0f, 0.0f, 0.0f},
    };
    std::vector<uint16_t> indices = {0, 1, 2, 0, 2, 3};

    filament::VertexBuffer::Builder quadVbBuilder;
    quadVbBuilder.vertexCount(static_cast<uint32_t>(vertices.size())).bufferCount(1);
    configureQuadVertex(quadVbBuilder);
    app.vertexBuffer = quadVbBuilder.build(*app.engine);
    app.vertexBuffer->setBufferAt(*app.engine, 0, bufferDescriptorFromVector(std::move(vertices)));

    app.indexBuffer = filament::IndexBuffer::Builder()
            .indexCount(static_cast<uint32_t>(indices.size()))
            .bufferType(filament::IndexBuffer::IndexType::USHORT)
            .build(*app.engine);
    app.indexBuffer->setBuffer(*app.engine, bufferDescriptorFromVector(std::move(indices)));

    app.quadEntity = utils::EntityManager::get().create();
    filament::RenderableManager::Builder(1)
            .boundingBox(DynamicRenderableMesh<QuadVertex, uint16_t>::defaultUnitBounds())
            .material(0, app.materialInstance)
            .geometry(0, filament::RenderableManager::PrimitiveType::TRIANGLES, app.vertexBuffer, app.indexBuffer, 0, 6)
            .culling(false)
            .receiveShadows(false)
            .castShadows(false)
            .build(*app.engine, app.quadEntity);
    app.engine->getTransformManager().create(app.quadEntity);

    app.starMaterialInstance = shared.starMaterial->createInstance();

    app.hudOverlay.init(shared.hudMaterial->createInstance());
    app.favorites.load();
    app.favorites.invalidateCache();
    app.prefetcher.start(app.folderIndex);
    return appPtr;
}

void spawnTornOffWindow(SharedRuntime& shared, PendingTearOff&& req) {
    const auto t0 = std::chrono::steady_clock::now();
    AppSettings s;
    s.thumbCellSize = req.thumbCellSize;
    s.navPaneWidthDip = req.navPaneWidthDip;
    s.explorerChromeVisible = req.chromeVisible;
    s.thumbCaptionsVisible = req.captionsVisible;
    s.thumbGalleryMode = req.galleryMode;
    s.useMoviePosters = req.useMoviePosters;
    s.onlineMediaArt = req.onlineMediaArt;
    s.sortOrder = (req.sortOrder == FolderSortOrder::Name) ? 1 : 0;
    s.sortAscending = req.sortAscending;

    int curX = 0, curY = 0;
    WindowRect initialRect = req.rect;
    if (platform::cursorScreenPos(curX, curY)) {
        initialRect.x = curX - req.grabX;
        initialRect.y = curY - req.grabY;
    }

    ExplorerWindow* src = shared.findWindow(req.sourceId);
    const bool reusedSpare = (shared.spareWindow != nullptr);
    std::unique_ptr<ExplorerWindow> winPtr;
    if (reusedSpare) {
        winPtr = std::move(shared.spareWindow);
        ExplorerWindow& w = *winPtr;
        w.thumbLayout.cellSize = std::clamp(s.thumbCellSize, 96, 512);
        w.navPaneWidthDip = std::clamp(s.navPaneWidthDip, 140, 520);
        w.explorerChromeVisible = s.explorerChromeVisible;
        w.thumbCaptionsVisible = s.thumbCaptionsVisible;
        w.thumbGalleryMode = s.thumbGalleryMode;
        w.useMoviePosters = s.useMoviePosters;
        w.onlineMediaArt = s.onlineMediaArt;
        w.thumbCache.setUseMoviePosters(w.useMoviePosters);
        w.thumbCache.setOnlineMediaArt(w.onlineMediaArt);
        w.folderIndex.setSortOrder(req.sortOrder, std::nullopt, req.sortAscending);
        if (src != nullptr) {
            w.explorerTheme = src->explorerTheme;
        }
        int curW = 0, curH = 0;
        w.windowHost.getClientSize(w.activeSlot, curW, curH);
        if (curW != initialRect.width || curH != initialRect.height) {
            w.windowHost.moveAndResizeSlot(w.activeSlot, initialRect, /*isHidden=*/true, w.suppressResizeRender);
        } else {
            w.windowHost.setSlotPosition(w.activeSlot, initialRect.x, initialRect.y);
        }
    } else {
        winPtr = createWindowApp(shared, initialRect, s, /*launchedIntoExplorer=*/true);
        winPtr->renderer.ensureUiResourcesInitialized();
    }
    const auto t1 = std::chrono::steady_clock::now();
    ExplorerWindow& win = *winPtr;
    win.thumbnailMode = true;
    win.filters.clearAll(/*refresh=*/false);
    win.renderer.applyBackgroundClearColors();

    // Transfer the torn-off tab's full state (history, scroll, selection) to the new window.
    win.explorerTabs.clear();
    win.explorerTabs.push_back(req.tab);
    win.activeTabIndex = 0;
    win.thumbFolderGen = 1;

    // Fast path: if the source window currently has this exact tab active, swap its already-uploaded
    // GPU thumbArrayTexture directly into the new window — 0ms thumbnail decode!
    bool transferredGpuThumbs = false;
    if (src != nullptr && src->thumbnailMode && src->thumbArrayTexture != nullptr &&
        src->activeTabIndex == req.tabIndex && src->thumbMaterialInstance != nullptr) {
        if (win.thumbMaterialInstance == nullptr) {
            win.thumbMaterialInstance = shared.thumbMaterial->createInstance();
            win.thumbMaterialInstance->setParameter("background", float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
        }
        win.thumbCache.start();
        std::swap(win.thumbArrayTexture, src->thumbArrayTexture);
        const filament::TextureSampler sampler = thumbArraySampler();
        win.thumbMaterialInstance->setParameter("thumbs", win.thumbArrayTexture, sampler);
        if (src->thumbArrayTexture != nullptr) {
            src->thumbMaterialInstance->setParameter("thumbs", src->thumbArrayTexture, sampler);
        } else {
            // Source handed its GPU thumb texture to the torn-off window; hide its stale grid
            // until pendingAsyncTabReload lazily allocates a fresh texture on demand.
            src->thumbGridMesh.hide(src->scene);
        }

        win.thumbFiles = src->thumbFiles;
        win.thumbFilenamesUtf8 = src->thumbFilenamesUtf8;
        win.thumbMediaOverlays = src->thumbMediaOverlays;
        win.thumbAspectRatios = src->thumbAspectRatios;
        win.thumbDirCount = src->thumbDirCount;
        win.thumbSelected = src->thumbSelected;
        win.thumbSelection = src->thumbSelection;
        win.thumbScrollY = src->thumbScrollY;
        win.thumbGpuSlots = src->thumbGpuSlots;
        for (auto& gs : win.thumbGpuSlots) {
            if (gs.occupied) gs.folderGeneration = win.thumbFolderGen;
        }
        win.thumbFileToSlot = src->thumbFileToSlot;
        win.thumbFailedIndices = src->thumbFailedIndices;
        win.thumbLruTick = src->thumbLruTick;

        win.filters.searchInput = src->filters.searchInput;
        win.filters.searchFocused = false;
        win.filters.searchDragSelecting = false;
        win.filters.searchInput.clearSelectionTo(win.filters.searchInput.text.size());
        win.filters.favoritesOnly = src->filters.favoritesOnly;
        win.filters.filterType = src->filters.filterType;
        win.filters.filterOrient = src->filters.filterOrient;
        win.filters.filterColor = src->filters.filterColor;
        win.filters.similarReviewActive = src->filters.similarReviewActive;
        win.filters.similarGroupedPaths = src->filters.similarGroupedPaths;
        win.filters.similarGroupCount = src->filters.similarGroupCount;

        if (win.thumbMediaOverlays.size() != win.thumbFiles.size()) {
            win.filters.populateThumbMediaOverlays();
        }

        if (win.thumbAspectRatios.size() != win.thumbFiles.size()) {
            win.thumbGrid.populateAspectRatios(/*probeUncachedImages=*/win.thumbGalleryMode);
        } else {
            win.thumbAspectGen++;
            win.cachedGalleryValid = false;
        }

        src->thumbGpuSlots = {};
        src->thumbFileToSlot.clear();
        src->thumbFailedIndices.clear();
        transferredGpuThumbs = true;
    }

    if (!transferredGpuThumbs) {
        win.thumbGrid.ensureResourcesInitialized();
    }

    win.folderIndex.setDirectory(req.tab.directory);
    win.folderWatcher.watch(req.tab.directory);
    if (!transferredGpuThumbs) {
        win.filters.syncThumbFilesFromFolderIndex(
                req.tab.selectedPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(req.tab.selectedPath),
                0);
        win.thumbScrollY = req.tab.scrollY;
    }
    win.thumbCache.setFolder(win.thumbFolderGen, win.thumbFiles);
    win.nav.scheduleMediaArtForCurrentFolder();
    win.updateWindowTitle(req.tab.directory);
    win.nav.prepareExplorerStateAndRegions(initialRect.width, initialRect.height);
    if (!transferredGpuThumbs) {
        win.thumbGrid.preloadVisibleBeforePresent(initialRect.width, initialRect.height, 80);
    }
    win.renderer.updateSlotLayout(win.active(), initialRect.width, initialRect.height);
    win.renderer.setSceneMode(true);

    if (platform::cursorScreenPos(curX, curY)) {
        const int nx = curX - req.grabX;
        const int ny = curY - req.grabY;
        win.windowHost.setSlotPosition(win.activeSlot, nx, ny);
        win.tearOffLastWinX = nx;
        win.tearOffLastWinY = ny;
    }
    if (platform::isPrimaryMouseButtonDown()) {
        win.tearOffDragActive = true;
        win.tearOffDragGrabX = req.grabX;
        win.tearOffDragGrabY = req.grabY;
        win.tearOffSourceWindowId = (src != nullptr) ? src->windowId : INVALID_WINDOW_ID;
        win.tearOffLeftSourceTabBar = false;
    }
    // Reveal + UpdateWindow FIRST, then present directly into the visible HWND so Windows DWM
    // latches the full rendered frame immediately (never a hollow border until mouse release).
    win.windowHost.revealFirstWindow(win.activeSlot);
    win.shown = true;
    win.renderer.renderSlot(win.active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
    win.needsRender = true;
    const auto t2 = std::chrono::steady_clock::now();
    win.resetCursorIdle(false);
    shared.windows.push_back(std::move(winPtr));

    // Remove the torn-off tab from the source window NON-BLOCKINGLY: kick off background folder
    // indexing for the remaining tab and redraw its tab bar immediately so the new window's
    // live drag never stalls waiting on disk I/O.
    if (src != nullptr && req.tabIndex < src->explorerTabs.size() && src->explorerTabs.size() > 1) {
        const bool closingActive = (req.tabIndex == src->activeTabIndex);
        src->explorerTabs.erase(src->explorerTabs.begin() + static_cast<std::ptrdiff_t>(req.tabIndex));
        if (src->activeTabIndex >= src->explorerTabs.size()) {
            src->activeTabIndex = src->explorerTabs.size() - 1;
        } else if (req.tabIndex < src->activeTabIndex) {
            src->activeTabIndex--;
        }
        if (closingActive) {
            src->filters.clearAll(/*refresh=*/false);
            const ExplorerTab& nextTab = src->explorerTabs[src->activeTabIndex];
            src->nav.applyFolderSettings(nextTab.directory);
            src->folderIndex.setDirectory(nextTab.directory);
            src->folderWatcher.watch(nextTab.directory);
            src->pendingAsyncTabReload = true;
            src->pendingAsyncTabFocus = nextTab.selectedPath.empty()
                    ? std::nullopt
                    : std::optional<std::filesystem::path>(nextTab.selectedPath);
            src->pendingAsyncTabScrollY = nextTab.scrollY;
            src->thumbFiles.clear();
            src->thumbFilenamesUtf8.clear();
            src->thumbMediaOverlays.clear();
            src->thumbAspectRatios.clear();
            src->thumbAspectGen++;
            src->cachedGalleryValid = false;
            src->thumbGridDirty = true;
        }
        src->uiDirty = true;
        src->needsRender = true;
    }

    const auto msCreate = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    const auto msRender = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
    const auto msTotal = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
    log("Tear-off window spawned in " + std::to_string(msTotal) + "ms (create=" +
            std::to_string(msCreate) + "ms, setup+render=" + std::to_string(msRender) +
            "ms, spare=" + std::to_string(reusedSpare ? 1 : 0) +
            ", gpuTransfer=" + std::to_string(transferredGpuThumbs ? 1 : 0) + ")");
}

void spawnImageViewerWindow(SharedRuntime& shared, PendingOpenImage&& req) {
    const auto t0 = std::chrono::steady_clock::now();
    const file_utils::FileStamp initialStamp = file_utils::readFileStamp(req.imagePath);
    LoadedImage img = decodeImageFile(req.imagePath, /*decodeAnimation=*/true);
    if (img.pixels == nullptr || img.width <= 0 || img.height <= 0) {
        if (ExplorerWindow* src = shared.findWindow(req.sourceId)) {
            src->modals.showToast("Open Failed",
                    "Could not decode " + utf8FromPath(req.imagePath.filename()),
                    ModalTone::Danger, 2800);
        }
        return;
    }

    const AppSettings saved = SettingsStore::loadForFolder(req.imagePath.parent_path());
    AppSettings s = saved;
    s.sortOrder = (req.sortOrder == FolderSortOrder::Name) ? 1 : 0;
    s.sortAscending = req.sortAscending;
    s.thumbCellSize = req.thumbCellSize;
    s.navPaneWidthDip = req.navPaneWidthDip;
    s.explorerChromeVisible = req.chromeVisible;
    s.thumbCaptionsVisible = req.captionsVisible;
    s.thumbGalleryMode = req.galleryMode;
    s.useMoviePosters = req.useMoviePosters;
    s.onlineMediaArt = req.onlineMediaArt;

    const ViewSizeMode vMode = req.initialViewSizeMode.has_value()
            ? *req.initialViewSizeMode
            : ((saved.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
                    : (saved.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80));
    s.viewSizeMode = (vMode == ViewSizeMode::Fullscreen) ? 1
            : (vMode == ViewSizeMode::Actual ? 2 : 0);
    const bool useFsBackdrop = (vMode == ViewSizeMode::Fullscreen || saved.blackBackground);
    const MonitorBounds mon = (req.monitor.width > 0 && req.monitor.height > 0)
            ? req.monitor
            : MonitorBounds{0, 0, DEFAULT_WINDOW_WIDTH, DEFAULT_WINDOW_HEIGHT};
    const WindowRect initialRect = useFsBackdrop
            ? WindowRect{mon.x, mon.y, mon.width, mon.height + WINDOW_ROWS_BELOW_MONITOR}
            : windowRectForImage(img.width, img.height, mon, vMode);

    // Always create a clean, lightweight Image View window at the exact target rect
    // (never consume shared.spareWindow, which carries a 268 MB thumbnail GPU texture array).
    std::unique_ptr<ExplorerWindow> winPtr = createWindowApp(shared, initialRect, s, /*launchedIntoExplorer=*/false);

    ExplorerWindow& app = *winPtr;
    app.parentWindowId = req.sourceId;
    app.fullscreen = (vMode == ViewSizeMode::Fullscreen);
    if (app.fullscreen || app.blackBackground) {
        app.fullscreenMonitor = mon;
    }
    app.currentFilePath = resolveFullPathKeepLink(req.imagePath);
    app.currentFileStamp = initialStamp;
    app.imageView.uploadDecodedImage(img, utf8FromPath(req.imagePath), false);
    if (app.fullscreen && !app.blackBackground) {
        app.windowHost.applyClipRegion(app.activeSlot, app.imageView.fittedRectInMonitor(), false);
    }
    app.updateWindowTitle(app.currentFilePath);
    app.folderIndex.setCurrentFile(app.currentFilePath);
    app.folderWatcher.watch(app.currentFilePath.parent_path());
    app.prefetcher.requestNeighbors();
    app.renderer.updateSlotLayout(app.active(), initialRect.width, initialRect.height);
    // Populate the swapchain before revealing so there is zero blank flash, then reveal +
    // raise to top, then present once more directly into the visible HWND so Windows DWM
    // unconditionally latches the live Vulkan frame immediately on top of Explorer.
    app.renderer.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
    app.windowHost.revealFirstWindow(app.activeSlot);
    app.shown = true;
    app.renderer.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
    app.windowHost.focusSlot(app.activeSlot);
    app.resetCursorIdle(false);
    if (req.startSlideshow) {
        app.imageView.toggleSlideshow();
    }
    shared.windows.push_back(std::move(winPtr));
    const auto msTotal = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
    log("Opened image viewer window over Explorer in " + std::to_string(msTotal) +
            "ms: " + utf8FromPath(req.imagePath));
}

void spawnExplorerWindow(SharedRuntime& shared, PendingNewExplorerWindow&& req) {
    const auto t0 = std::chrono::steady_clock::now();
    const std::filesystem::path cleanDir = resolveFullPath(stripTrailingSeparators(req.directory));
    std::error_code dirEc;
    if (cleanDir.empty() || !std::filesystem::is_directory(cleanDir, dirEc) || dirEc) return;

    const AppSettings saved = SettingsStore::loadForFolder(cleanDir);
    ExplorerWindow* src = shared.findWindow(req.sourceId);

    const MonitorBounds mon = (req.monitor.width > 0 && req.monitor.height > 0)
            ? req.monitor
            : MonitorBounds{0, 0, DEFAULT_WINDOW_WIDTH, DEFAULT_WINDOW_HEIGHT};
    WindowRect initialRect = NavigationController::defaultExplorerWindowRect(mon);
    if (src != nullptr && src->thumbnailMode && !src->explorerMaximized) {
        const WindowRect srcRect = src->currentWindowRect();
        if (srcRect.width >= MIN_WINDOW_SIZE && srcRect.height >= MIN_WINDOW_SIZE) {
            constexpr int kCascadePx = 36;
            const int maxX = mon.x + std::max(0, mon.width - srcRect.width);
            const int maxY = mon.y + std::max(0, mon.height - srcRect.height);
            initialRect = {
                std::clamp(srcRect.x + kCascadePx, mon.x, maxX),
                std::clamp(srcRect.y + kCascadePx, mon.y, maxY),
                srcRect.width,
                srcRect.height
            };
        }
    }

    const bool reusedSpare = (shared.spareWindow != nullptr);
    std::unique_ptr<ExplorerWindow> winPtr;
    if (reusedSpare) {
        winPtr = std::move(shared.spareWindow);
        ExplorerWindow& w = *winPtr;
        w.nav.applyFolderSettings(cleanDir);
        if (src != nullptr) {
            w.explorerTheme = src->explorerTheme;
        }
        int curW = 0, curH = 0;
        w.windowHost.getClientSize(w.activeSlot, curW, curH);
        if (curW != initialRect.width || curH != initialRect.height) {
            w.windowHost.moveAndResizeSlot(w.activeSlot, initialRect, /*isHidden=*/true, w.suppressResizeRender);
        } else {
            w.windowHost.setSlotPosition(w.activeSlot, initialRect.x, initialRect.y);
        }
    } else {
        winPtr = createWindowApp(shared, initialRect, saved, /*launchedIntoExplorer=*/true);
        winPtr->renderer.ensureUiResourcesInitialized();
    }

    ExplorerWindow& win = *winPtr;
    win.thumbGrid.ensureResourcesInitialized();
    win.thumbnailMode = true;
    win.filters.clearAll(/*refresh=*/false);
    win.renderer.applyBackgroundClearColors();
    win.explorerTabs.clear();
    ExplorerTab tab;
    tab.directory = cleanDir;
    win.explorerTabs.push_back(std::move(tab));
    win.activeTabIndex = 0;
    win.thumbFolderGen = 1;
    win.thumbScrollY = 0.0;

    win.folderIndex.setDirectory(cleanDir);
    win.folderWatcher.watch(cleanDir);
    win.filters.syncThumbFilesFromFolderIndex(std::nullopt, 0);
    win.nav.syncActiveTabState(cleanDir);
    win.thumbCache.setFolder(win.thumbFolderGen, win.thumbFiles);
    win.nav.scheduleMediaArtForCurrentFolder();
    win.updateWindowTitle(cleanDir);
    win.nav.prepareExplorerStateAndRegions(initialRect.width, initialRect.height);
    win.thumbGrid.preloadVisibleBeforePresent(initialRect.width, initialRect.height, 350);
    win.renderer.updateSlotLayout(win.active(), initialRect.width, initialRect.height);
    win.renderer.setSceneMode(true);
    win.renderer.renderSlot(win.active(), /*waitForPresent=*/true, /*revealIfFirst=*/true);
    win.resetCursorIdle(false);
    shared.windows.push_back(std::move(winPtr));

    const auto msTotal = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
    log("Opened new Explorer window in " + std::to_string(msTotal) + "ms"
            + (reusedSpare ? " (reused spare): " : ": ") + utf8FromPath(cleanDir));
}

void tickWindowApp(ExplorerWindow& app) {
    app.modals.tick();
    if (!app.modals.isActive() && !app.modals.isTransferInProgress()) {
        app.commands.processPending();
    }
    if (app.pendingAsyncTabReload && app.folderIndex.isReady()) {
        app.pendingAsyncTabReload = false;
        const auto focus = std::exchange(app.pendingAsyncTabFocus, std::nullopt);
        const auto scrollY = std::exchange(app.pendingAsyncTabScrollY, std::nullopt);
        app.thumbGrid.ensureResourcesInitialized();
        app.filters.syncThumbFilesFromFolderIndex(focus, 0);
        const int fbW = app.active().viewportWidth;
        const int fbH = app.active().viewportHeight;
        app.nav.prepareExplorerStateAndRegions(fbW, fbH);
        if (scrollY.has_value()) {
            const ThumbGridMetrics gm = app.thumbGrid.computeMetrics(fbW, fbH);
            app.thumbScrollY = std::clamp(*scrollY, 0.0, gm.maxScrollY);
        } else {
            app.thumbScrollY = 0.0;
            app.thumbGrid.ensureSelectedVisible(fbW, fbH);
        }
        app.updateWindowTitle(app.activeFolderPath());
        app.thumbQueueDirty = true;
        app.thumbGridDirty = true;
        app.uiDirty = true;
        app.needsRender = true;
    }
    if (!app.modals.isTransferInProgress() && app.folderWatcher.consumeDebouncedChange()) {
        app.handleExternalFolderChange();
    }
    if (!app.modals.isTransferInProgress()) {
        app.favorites.pollExternalChange();
    }
    app.activeViewMode().onTick(app);
    if (app.tabDragging && !platform::isPrimaryMouseButtonDown()) {
        app.nav.cancelTabDrag();
    }
    if (app.tearOffDragActive) {
        if (!platform::isPrimaryMouseButtonDown()) {
            app.tearOffDragActive = false;
            app.tearOffSourceWindowId = INVALID_WINDOW_ID;
            app.tearOffLeftSourceTabBar = true;
        } else {
            int cx = 0, cy = 0;
            if (platform::cursorScreenPos(cx, cy)) {
                WindowId dockTargetId = INVALID_WINDOW_ID;
                int tx = 0, ty = 0;
                if (tryFindDockTarget(app, cx, cy, dockTargetId, tx, ty)) {
                    app.tearOffDragActive = false;
                    app.shared->pendingDock = PendingDock{app.windowId, dockTargetId, tx, ty, /*continueDragging=*/true};
                } else {
                    const int nx = cx - app.tearOffDragGrabX;
                    const int ny = cy - app.tearOffDragGrabY;
                    if (nx != app.tearOffLastWinX || ny != app.tearOffLastWinY) {
                        app.windowHost.setSlotPosition(app.activeSlot, nx, ny);
                        app.tearOffLastWinX = nx;
                        app.tearOffLastWinY = ny;
                    }
                }
            }
        }
    }
    app.updateCursorAutoHide();
    app.modals.tickToastTimer();
    if (app.needsRender) {
        app.renderer.renderSlot(app.active());
    }
}

void run(StartupTarget target) {
    glfwSetErrorCallback(onGlfwError);
    if (!glfwInit()) throw std::runtime_error("GLFW could not be started");
    log("GLFW initialized");

    SharedRuntime shared;
    try {
        shared.initEngineAndMaterials();
        const std::filesystem::path startupDir = target.isDirectory ? target.path : target.path.parent_path();
        const AppSettings savedSettings = SettingsStore::loadForFolder(startupDir);
        const ThumbLayout initLayout{std::clamp(savedSettings.thumbCellSize, 96, 512)};
        const ViewSizeMode initViewMode = (savedSettings.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
                : (savedSettings.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
        log("Settings loaded: view_mode=" + std::to_string(savedSettings.viewSizeMode)
                + ", sort=" + std::to_string(savedSettings.sortOrder)
                + ", thumb_size=" + std::to_string(initLayout.cellSize)
                + ", black_bg=" + std::to_string(savedSettings.blackBackground ? 1 : 0)
                + ", explorer_chrome=" + std::to_string(savedSettings.explorerChromeVisible ? 1 : 0));

        // Open on whichever monitor currently holds the mouse cursor!
        const platform::Rect cursorMonRect = platform::monitorBoundsAtCursor();
        const platform::Rect cursorWorkRect = platform::monitorWorkAreaAtCursor();
        const MonitorBounds launchMonitor{
            cursorMonRect.x, cursorMonRect.y, cursorMonRect.width, cursorMonRect.height
        };
        const MonitorBounds launchWorkArea{
            cursorWorkRect.x, cursorWorkRect.y, cursorWorkRect.width, cursorWorkRect.height
        };
        const size_t initialThumbCount =
                target.folderDirs.size() + target.folderAllFiles.size();
        WindowRect initialRect;
        if (target.isDirectory) {
            initialRect = savedSettings.explorerChromeVisible
                    ? NavigationController::defaultExplorerWindowRect(launchWorkArea)
                    : centeredThumbWindowRect(initialThumbCount, launchWorkArea, initLayout);
        } else {
            const bool initFs = (initViewMode == ViewSizeMode::Fullscreen);
            if (initFs || savedSettings.blackBackground) {
                initialRect = {launchMonitor.x, launchMonitor.y, launchMonitor.width, launchMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
            } else {
                initialRect = windowRectForImage(target.image.width, target.image.height, launchWorkArea, initViewMode);
            }
        }
        log("Launch monitor (at cursor): " + std::to_string(launchMonitor.width) + "x" + std::to_string(launchMonitor.height)
                + " at (" + std::to_string(launchMonitor.x) + "," + std::to_string(launchMonitor.y) + "), initial rect: "
                + std::to_string(initialRect.width) + "x" + std::to_string(initialRect.height));

        auto firstWin = createWindowApp(shared, initialRect, savedSettings, target.launchedIntoExplorer);
        ExplorerWindow& app = *firstWin;

        if (target.isDirectory) {
            app.thumbGrid.ensureResourcesInitialized();
            app.renderer.ensureUiResourcesInitialized();
            app.thumbnailMode = true;
            app.renderer.applyBackgroundClearColors();
            app.thumbFolderGen = 1;
            app.thumbDirCount = target.folderDirs.size();
            app.thumbFiles.clear();
            app.thumbFilenamesUtf8.clear();
            app.thumbFiles.reserve(
                    target.folderDirs.size() + target.folderAllFiles.size());
            for (auto& d : target.folderDirs) app.thumbFiles.push_back(std::move(d));
            for (auto& f : target.folderAllFiles) app.thumbFiles.push_back(std::move(f));
            app.filters.populateThumbMediaOverlays();
            app.thumbGrid.populateAspectRatios(/*probeUncachedImages=*/app.thumbGalleryMode);
            app.thumbSelected = 0;
            app.thumbSelection.clear();
            if (!app.thumbFiles.empty()) app.thumbSelection.selectOnly(app.thumbFiles[0]);
            app.thumbScrollY = 0.0;
            app.folderIndex.setDirectory(target.path);
            app.folderWatcher.watch(target.path);
            app.nav.syncActiveTabState(target.path);
            app.thumbCache.setFolder(app.thumbFolderGen, app.thumbFiles);
            app.nav.scheduleMediaArtForCurrentFolder();
            app.updateWindowTitle(target.path);
            app.nav.prepareExplorerStateAndRegions(initialRect.width, initialRect.height);
            app.thumbGrid.preloadVisibleBeforePresent(initialRect.width, initialRect.height, 550);
            app.renderer.updateSlotLayout(app.active(), initialRect.width, initialRect.height);
            app.renderer.setSceneMode(true);
            app.renderer.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/true);
        } else {
            app.fullscreen = (app.viewSizeMode == ViewSizeMode::Fullscreen);
            if (app.fullscreen || app.blackBackground) {
                app.fullscreenMonitor = launchMonitor;
            }
            app.currentFilePath = resolveFullPathKeepLink(target.path);
            app.currentFileStamp = file_utils::readFileStamp(app.currentFilePath);
            app.imageView.uploadDecodedImage(target.image, utf8FromPath(target.path), false);
            if (app.fullscreen && !app.blackBackground) {
                app.windowHost.applyClipRegion(app.activeSlot, app.imageView.fittedRectInMonitor(), false);
            }
            app.updateWindowTitle(app.currentFilePath);
            app.folderIndex.setCurrentFile(app.currentFilePath);
            app.folderWatcher.watch(app.currentFilePath.parent_path());
            app.prefetcher.requestNeighbors();
            app.renderer.updateSlotLayout(app.active(), initialRect.width, initialRect.height);
            app.renderer.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/true);
        }

        app.resetCursorIdle(false);
        shared.windows.push_back(std::move(firstWin));
        log("Main event loop started");

        while (!shared.windows.empty()) {
            if (shared.pendingTearOff.has_value()) {
                try {
                    PendingTearOff req = std::exchange(shared.pendingTearOff, std::nullopt).value();
                    spawnTornOffWindow(shared, std::move(req));
                } catch (const std::exception& e) {
                    logError(std::string("spawnTornOffWindow exception: ") + e.what());
                } catch (...) {
                    logError("spawnTornOffWindow unknown exception");
                }
            }
            if (shared.pendingDock.has_value()) {
                try {
                    PendingDock req = std::exchange(shared.pendingDock, std::nullopt).value();
                    dockWindowIntoTarget(shared, std::move(req));
                } catch (const std::exception& e) {
                    logError(std::string("dockWindowIntoTarget exception: ") + e.what());
                } catch (...) {
                    logError("dockWindowIntoTarget unknown exception");
                }
            }
            if (shared.pendingOpenImage.has_value()) {
                try {
                    PendingOpenImage req = std::exchange(shared.pendingOpenImage, std::nullopt).value();
                    spawnImageViewerWindow(shared, std::move(req));
                } catch (const std::exception& e) {
                    logError(std::string("spawnImageViewerWindow exception: ") + e.what());
                } catch (...) {
                    logError("spawnImageViewerWindow unknown exception");
                }
            }
            if (shared.pendingNewExplorer.has_value()) {
                try {
                    PendingNewExplorerWindow req = std::exchange(shared.pendingNewExplorer, std::nullopt).value();
                    spawnExplorerWindow(shared, std::move(req));
                } catch (const std::exception& e) {
                    logError(std::string("spawnExplorerWindow exception: ") + e.what());
                } catch (...) {
                    logError("spawnExplorerWindow unknown exception");
                }
            }
            double waitSeconds = 0.05;
            for (size_t i = 0; i < shared.windows.size(); ) {
                ExplorerWindow& w = *shared.windows[i];
                if (w.closeRequested ||
                    glfwWindowShouldClose(w.slots[0].window) ||
                    glfwWindowShouldClose(w.slots[1].window)) {
                    const WindowId dyingId = w.windowId;
                    ExplorerWindow* focusAfter = shared.findWindow(w.parentWindowId);
                    if (focusAfter == nullptr || focusAfter->windowId == dyingId) {
                        focusAfter = nullptr;
                        for (auto& other : shared.windows) {
                            if (other && other->windowId != dyingId && !other->closeRequested) {
                                focusAfter = other.get();
                                break;
                            }
                        }
                    }
                    // Bring the Explorer window underneath right back to the top BEFORE destroying
                    // this window so Windows never drops focus to another app behind us!
                    if (focusAfter != nullptr) {
                        focusAfter->favorites.syncFrom(w.favorites);
                        focusAfter->favorites.invalidateCache();
                        focusAfter->favorites.pollExternalChange(/*force=*/true);
                        focusAfter->windowHost.focusSlot(focusAfter->activeSlot);
                        focusAfter->explorerFocused = true;
                        focusAfter->starDirty = true;
                        focusAfter->uiDirty = true;
                        focusAfter->needsRender = true;
                    }
                    w.destroy();
                    shared.windows.erase(shared.windows.begin() + static_cast<std::ptrdiff_t>(i));
                    if (focusAfter != nullptr) {
                        focusAfter->windowHost.focusSlot(focusAfter->activeSlot);
                    }
                    continue;
                }
                try {
                    tickWindowApp(w);
                } catch (const std::exception& e) {
                    logError(std::string("tickWindowApp exception: ") + e.what());
                    w.modals.showToast("Unexpected Error", e.what(), ModalTone::Danger, 3200);
                } catch (...) {
                    logError("tickWindowApp unknown exception");
                    w.modals.showToast("Unexpected Error", "An error occurred while updating the view.", ModalTone::Danger, 3200);
                }
                if (w.thumbnailMode && w.thumbCache.hasPendingWork()) {
                    waitSeconds = std::min(waitSeconds, 0.012);
                }
                if (w.thumbnailMode && shared.mediaArt.hasPendingOrCompletedWork()) {
                    waitSeconds = std::min(waitSeconds, 0.025);
                }
                if (w.thumbnailMode && w.hoverPreview.isBusy()) {
                    waitSeconds = std::min(waitSeconds, w.hoverPreview.isActive() ? 0.008 : 0.025);
                }
                if (!w.thumbnailMode && !w.animPlayer.isPaused() && w.animPlayer.isAnimated()) {
                    const auto now = std::chrono::steady_clock::now();
                    const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                            w.animPlayer.nextFrameTime() - now).count();
                    waitSeconds = std::min(waitSeconds, std::max(0.004, static_cast<double>(remMs) * 0.001));
                }
                if (w.hasActiveToast()) {
                    waitSeconds = std::min(waitSeconds, w.modals.isToastAnimating() ? 0.008 : 0.030);
                }
                if (w.thumbnailMode && w.filters.searchFocused && !w.modals.isActive()) {
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - w.filters.searchCaretEpoch).count();
                    const bool vis = ((ms / 530) % 2) == 0;
                    if (vis != w.filters.lastSearchCaretVisible) {
                        w.uiDirty = true;
                        w.needsRender = true;
                    }
                    waitSeconds = std::min(waitSeconds, 0.08);
                }
                if (w.hasActiveAsyncWork()) {
                    waitSeconds = std::min(waitSeconds, 0.015);
                }
                if (w.modals.isActive() && !w.modals.state().config.isProgress && w.modals.state().config.hasInput) {
                    waitSeconds = std::min(waitSeconds, 0.08);
                }
                if (w.needsRender) {
                    waitSeconds = std::min(waitSeconds, 0.008);
                }
                if (w.tearOffDragActive) {
                    waitSeconds = std::min(waitSeconds, 0.004);
                }
                if (!w.modals.isActive() && !w.modals.isTransferInProgress() && w.hasPendingCommands()) {
                    waitSeconds = 0.0;
                }
                i++;
            }
            if (shared.windows.empty()) break;
            if (shared.pendingTearOff.has_value() || shared.pendingDock.has_value() ||
                shared.pendingOpenImage.has_value() || shared.pendingNewExplorer.has_value()) continue;

            // Quietly pre-warm one hidden spare Explorer window whenever any window has 2+ tabs
            // and the UI is idle, so tearing off a tab opens in ~5ms with zero creation stall.
            // Defer thumbArrayTexture (~268 MB VRAM) until actual tear-off (which swaps or creates lazily).
            if (shared.spareWindow == nullptr) {
                ExplorerWindow* multiTabWin = nullptr;
                bool anyBusy = false;
                for (auto& wp : shared.windows) {
                    if (!wp) continue;
                    if (wp->tabDragging || wp->tearOffDragActive || wp->navSplitterDragging ||
                        wp->navScrollbarDragging || wp->gridScrollbarDragging ||
                        wp->needsRender || wp->pendingAsyncTabReload || wp->modals.isActive() ||
                        wp->hasPendingCommands()) {
                        anyBusy = true;
                        break;
                    }
                    if (wp->thumbnailMode && wp->explorerTabs.size() >= 2 && multiTabWin == nullptr) {
                        multiTabWin = wp.get();
                    }
                }
                if (!anyBusy && multiTabWin != nullptr) {
                    const WindowRect matchRect = multiTabWin->currentWindowRect();
                    if (matchRect.width >= MIN_WINDOW_SIZE && matchRect.height >= MIN_WINDOW_SIZE) {
                        AppSettings spareSettings;
                        spareSettings.thumbCellSize = multiTabWin->thumbLayout.cellSize;
                        spareSettings.navPaneWidthDip = multiTabWin->navPaneWidthDip;
                        spareSettings.explorerChromeVisible = multiTabWin->explorerChromeVisible;
                        spareSettings.thumbCaptionsVisible = multiTabWin->thumbCaptionsVisible;
                        spareSettings.thumbGalleryMode = multiTabWin->thumbGalleryMode;
                        spareSettings.useMoviePosters = multiTabWin->useMoviePosters;
                        spareSettings.onlineMediaArt = multiTabWin->onlineMediaArt;
                        spareSettings.sortOrder = (multiTabWin->folderIndex.sortOrder() == FolderSortOrder::Name) ? 1 : 0;
                        spareSettings.sortAscending = multiTabWin->folderIndex.sortAscending();
                        auto sp = createWindowApp(shared, matchRect, spareSettings, /*launchedIntoExplorer=*/true);
                        sp->renderer.ensureUiResourcesInitialized();
                        shared.spareWindow = std::move(sp);
                    }
                }
            }

            if (waitSeconds > 0.0) {
                glfwWaitEventsTimeout(waitSeconds);
            } else {
                glfwPollEvents();
            }
        }
        log("Main event loop exited (all windows closed)");
    } catch (...) {
        target.image.release();
        shared.destroy();
        glfwTerminate();
        throw;
    }

    shared.destroy();
    glfwTerminate();
}

}  // namespace

int main(int argc, char** argv) {
    platform::initConsoleState();

    const CommandLineOptions options = parseCommandLine(argc, argv);
    if (options.install || options.uninstall) {
        const InstallResult result = options.uninstall ? runUninstall() : runInstall();
        const bool wroteConsole = platform::writeConsole(result.summary);
        if (!wroteConsole) {
            const char* title = options.uninstall
                    ? (result.success ? "epsydo uninstalled" : "epsydo uninstall failed")
                    : (result.success ? "epsydo installed" : "epsydo install failed");
            platform::showMessageDialog(nullptr, title, result.summary, !result.success);
        }
        return result.success ? 0 : 1;
    }

    app_log::initLogging();
    utils::Panic::setPanicHandler(onFilamentPanic, nullptr);

    log(std::string("=== epsydo started (build ") + __DATE__ + " " + __TIME__ + ") ===");

    std::filesystem::path cleanTarget;
    if (options.imagePath.empty()) {
        cleanTarget = stripTrailingSeparators(platform::userHomeDir());
        log("Startup with no args -> launching Explorer View at home folder: " + utf8FromPath(cleanTarget));
    } else {
        cleanTarget = stripTrailingSeparators(options.imagePath);
        log("Startup target: " + utf8FromPath(cleanTarget));
    }
    std::error_code fsEc;
    if (!std::filesystem::exists(cleanTarget, fsEc) || fsEc) {
        logError("Startup target does not exist: " + utf8FromPath(cleanTarget));
        app_log::shutdownLogging();
        showUserMessage("Path does not exist: " + utf8FromPath(cleanTarget), true);
        return 1;
    }
    const platform::ShellShortcutInfo startupLnk = platform::resolveShellShortcut(cleanTarget);
    if (startupLnk.isShortcut && !startupLnk.hasArguments && startupLnk.targetExists &&
        (startupLnk.targetIsDirectory || FolderIndex::isSupportedImageExtension(startupLnk.targetPath))) {
        cleanTarget = startupLnk.targetPath;
    }

    StartupTarget target;
    target.path = cleanTarget;
    if (std::filesystem::is_directory(cleanTarget, fsEc) && !fsEc) {
        target.isDirectory = true;
        target.launchedIntoExplorer = true;
        const AppSettings initSettings = SettingsStore::loadForFolder(cleanTarget);
        FolderIndex probe;
        probe.setSortOrder(
                initSettings.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified,
                std::nullopt,
                initSettings.sortAscending);
        probe.setDirectory(cleanTarget);
        target.folderDirs = probe.allDirectories();
        target.folderAllFiles = probe.allNonDirectoryFiles();
        log("Startup directory indexed: dirs=" + std::to_string(target.folderDirs.size())
                + ", files=" + std::to_string(target.folderAllFiles.size()));
    } else {
        std::error_code sizeEc;
        if (std::filesystem::file_size(cleanTarget, sizeEc) == 0 && !sizeEc) {
            logError("Startup image file is empty: " + utf8FromPath(cleanTarget));
            app_log::shutdownLogging();
            showUserMessage("Image file is empty: " + utf8FromPath(cleanTarget), true);
            return 1;
        }
        target.image = decodeImageFile(cleanTarget, /*decodeAnimation=*/true);
        if (target.image.pixels == nullptr) {
            logError("Startup image decode failed: " + utf8FromPath(cleanTarget) + " (" + target.image.error + ")");
            app_log::shutdownLogging();
            showUserMessage(target.image.error, true);
            return 1;
        }
    }

    try {
        run(std::move(target));
    } catch (const std::exception& error) {
        app_log::reportFatalException(error.what(), "Unhandled std::exception in main");
        return 1;
    } catch (...) {
        app_log::reportFatalException("Unknown exception in main", "Unhandled exception in main");
        return 1;
    }

    app_log::shutdownLogging();
    log("=== epsydo exited cleanly ===");
    return 0;
}
