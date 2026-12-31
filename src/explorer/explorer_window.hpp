#pragma once

#include "media/animation_player.hpp"
#include "explorer/app_types.hpp"
#include "explorer/batch_ops_controller.hpp"
#include "explorer/command_router.hpp"
#include "explorer/explorer_context_menu.hpp"
#include "ui/theme.hpp"
#include "explorer/explorer_ui.hpp"
#include "explorer/favorites_controller.hpp"
#include "ui/filament_helpers.hpp"
#include "explorer/file_ops_controller.hpp"
#include "explorer/filter_controller.hpp"
#include "core/folder_index.hpp"
#include "core/folder_watcher.hpp"
#include "explorer/hover_preview_player.hpp"
#include "ui/hud_overlay.hpp"
#include "media/image_io.hpp"
#include "media/image_prefetcher.hpp"
#include "explorer/image_view_controller.hpp"
#include "core/item_selection.hpp"
#include "media/media_decode.hpp"
#include "explorer/modal_controller.hpp"
#include "ui/modal_dialog.hpp"
#include "explorer/navigation_controller.hpp"
#include "platform/platform.hpp"
#include "core/progress_task.hpp"
#include "explorer/shared_runtime.hpp"
#include "media/slideshow_controller.hpp"
#include "media/thumb_cache.hpp"
#include "explorer/thumb_grid_controller.hpp"
#include "ui/toast_overlay.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_input_router.hpp"
#include "ui/ui_menu.hpp"
#include "ui/ui_overlay_stack.hpp"
#include "ui/ui_text_input.hpp"
#include "explorer/view_mode/view_mode.hpp"
#include "explorer/window_renderer.hpp"

#include <filament/Camera.h>
#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/MaterialInstance.h>
#include <filament/Scene.h>
#include <filament/Texture.h>
#include <filament/VertexBuffer.h>
#include <utils/Entity.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct ExplorerWindow : public IUiWindowHost {
    ExplorerWindow() { inputRouter.setOverlays(&overlays); }
    ~ExplorerWindow() override { destroy(); }
    ExplorerWindow(const ExplorerWindow&) = delete;
    ExplorerWindow& operator=(const ExplorerWindow&) = delete;
    ExplorerWindow(ExplorerWindow&&) = delete;
    ExplorerWindow& operator=(ExplorerWindow&&) = delete;

    // -------------------------------------------------------------------------
    // Core window, Filament scene, and rendering state
    // -------------------------------------------------------------------------
    WindowId windowId = INVALID_WINDOW_ID;
    SharedRuntime* shared = nullptr;
    WindowId parentWindowId = INVALID_WINDOW_ID;  // Explorer window that opened this Image View
    bool destroyed = false;
    platform::WindowHost windowHost;
    std::string currentTitle = "epsydo";
    std::filesystem::path currentFilePath;
    file_utils::FileStamp currentFileStamp;
    WindowSlot slots[2];
    int activeSlot = 0;

    filament::Engine* engine = nullptr;  // Non-owning pointer to shared->engine
    filament::Scene* scene = nullptr;
    filament::Camera* camera = nullptr;
    utils::Entity cameraEntity;

    // Single-image rendering resources.
    filament::MaterialInstance* materialInstance = nullptr;
    filament::VertexBuffer* vertexBuffer = nullptr;
    filament::IndexBuffer* indexBuffer = nullptr;
    filament::Texture* imageTexture = nullptr;
    utils::Entity quadEntity;
    bool quadInScene = false;
    bool hasLoadedImage = false;
    bool showingEmptyMessage = false;

    // Thumbnail grid rendering resources (single draw call via SAMPLER_2D_ARRAY).
    filament::MaterialInstance* thumbMaterialInstance = nullptr;
    filament::Texture* thumbArrayTexture = nullptr;
    DynamicRenderableMesh<ThumbVertex, uint32_t> thumbGridMesh;

    // Favorite star overlay rendering resources (transparent SDF star rendered on top).
    filament::MaterialInstance* starMaterialInstance = nullptr;
    DynamicRenderableMesh<QuadVertex, uint32_t> starMesh;
    bool starDirty = true;

    // HUD pinned status overlay controller.
    HudOverlay hudOverlay;

    // Non-blocking popup overlay stack (Toast -> Dropdown -> ContextMenu -> Modal), input router & controllers.
    UiOverlayStack overlays;
    UiInputRouter inputRouter;
    ModalController modals{*this};
    FileOpsController fileOps{*this};
    BatchOpsController batchOps{*this};
    FilterController filters{*this};
    FavoritesController favorites{*this};
    ImageViewController imageView{*this};
    ThumbGridController thumbGrid{*this};
    NavigationController nav{*this};
    WindowRenderer renderer{*this};
    CommandRouter commands{*this};

    // Image view transform (Zoom & Pan + non-destructive Rotate & Flip).
    double zoomLevel = 1.0;
    double panPxX = 0.0;
    double panPxY = 0.0;
    bool panningImage = false;
    double panLastCursorX = 0.0;
    double panLastCursorY = 0.0;
    int viewRotationQuad = 0;  // 0, 1, 2, 3 -> 0/90/180/270 deg CW
    bool viewFlipH = false;
    bool viewFlipV = false;

    // Animated GIF / WebP playback & slideshow controllers.
    AnimationPlayer animPlayer;
    SlideshowController slideshow;

    // Explorer UI overlay rendering resources.
    Theme explorerTheme;
    filament::MaterialInstance* uiMaterialInstance = nullptr;
    int boundUiFontDpiKey = 0;
    filament::Texture* boundUiFontTexture = nullptr;
    uint64_t boundUiFontGen = 0;
    DynamicRenderableMesh<UiVertex, uint32_t> uiMesh;
    bool uiDirty = true;

    // Explorer View state (tabs, shell namespace tree, filters, search, modals).
    bool launchedIntoExplorer = false;
    bool explorerChromeVisible = true;
    bool thumbCaptionsVisible = true;
    bool thumbGalleryMode = false;
    bool useMoviePosters = false;
    bool onlineMediaArt = true;
    std::vector<float> thumbAspectRatios;
    uint64_t thumbAspectGen = 0;
    mutable ThumbGridMetrics cachedGalleryMetrics;
    mutable bool cachedGalleryValid = false;
    mutable int cachedGalleryFbW = 0;
    mutable int cachedGalleryFbH = 0;
    mutable int cachedGalleryGridX = 0;
    mutable int cachedGalleryGridW = 0;
    mutable int cachedGalleryGridH = 0;
    mutable int cachedGalleryCellSize = 0;
    mutable bool cachedGalleryChrome = true;
    mutable uint64_t cachedGalleryFolderGen = 0;
    mutable uint64_t cachedGalleryAspectGen = 0;
    mutable size_t cachedGalleryFileCount = 0;
    mutable size_t cachedGalleryDirCount = 0;
    bool explorerMaximized = false;
    bool explorerFocused = true;
    WindowRect explorerSavedRect{};
    bool hasExplorerSavedRect = false;
    WindowRect explorerRestoreRect{};
    int navPaneWidthDip = 232;
    float navScrollY = 0.0f;
    bool navSplitterDragging = false;
    bool navScrollbarDragging = false;
    float navScrollbarDragOffsetY = 0.0f;
    bool gridScrollbarDragging = false;
    float gridScrollbarDragOffsetY = 0.0f;
    ExplorerHitResult explorerPressedHit{};
    bool explorerPressedMiddle = false;
    bool tabDragging = false;
    size_t tabDragIndex = 0;
    float tabDragStartX = 0.0f;
    float tabDragStartY = 0.0f;
    float tabDragGrabOffsetX = 0.0f;
    float tabDragOffsetX = 0.0f;
    float tabDragDetachThresholdDip = 10.0f;
    bool tearOffDragActive = false;
    int tearOffDragGrabX = 60;
    int tearOffDragGrabY = 20;
    int tearOffLastWinX = INT32_MIN;
    int tearOffLastWinY = INT32_MIN;
    WindowId tearOffSourceWindowId = INVALID_WINDOW_ID;
    bool tearOffLeftSourceTabBar = true;
    bool navInitialized = false;
    std::vector<ExplorerTab> explorerTabs;
    size_t activeTabIndex = 0;
    std::vector<NavTreeItem> navRoots;
    ExplorerControls controls;
    ExplorerRegions explorerRegions;
    ExplorerUiState explorerState;
    std::unique_ptr<LayoutManager> layoutManager =
            std::make_unique<ExplorerLayout>(explorerRegions, explorerState, controls);
    std::vector<ExplorerTileCaption> currentVisibleCaptions;
    std::vector<ExplorerTileTvOverlay> currentVisibleTvOverlays;
    std::vector<UiRect> currentSelectedTiles;

    // Resize-path caches so live window scaling does zero disk I/O or tree flattening.
    std::filesystem::path cachedBreadcrumbDir;
    std::filesystem::path cachedNavActiveDir;
    bool navRowsCacheDirty = true;
    std::filesystem::path cachedStatusPath;
    uint64_t cachedStatusFolderGen = 0;
    std::string cachedStatusSizeSuffix;
    std::vector<std::string> thumbFilenamesUtf8;
    std::vector<std::optional<media_art::MediaOverlayInfo>> thumbMediaOverlays;
    uint64_t lastScheduledThumbGen = 0;
    int lastScheduledFirstRow = -1;
    int lastScheduledLastRow = -1;
    int lastScheduledCols = -1;
    size_t lastScheduledSelected = static_cast<size_t>(-1);
    int lastPresentedWidth = 0;
    int lastPresentedHeight = 0;
    bool resizePendingPresent = false;

    // Pending Explorer/window deferred command queue & async tab reload state.
    std::vector<WindowCommand> pendingCommands;
    bool pendingAsyncTabReload = false;
    std::optional<std::filesystem::path> pendingAsyncTabFocus;
    std::optional<double> pendingAsyncTabScrollY;

    // Thumbnail mode state.
    ThumbLayout thumbLayout;
    bool thumbnailMode = false;
    bool pendingDoubleClickOpen = false;

    bool thumbGridDirty = false;
    bool thumbQueueDirty = false;
    uint64_t thumbFolderGen = 0;
    uint64_t folderThumbInvalidatedGen = 0;
    uint64_t thumbLruTick = 0;
    std::vector<std::filesystem::path> thumbFiles;
    size_t thumbDirCount = 0;
    size_t thumbSelected = 0;       // The focused item: where the arrow keys move from.
    ItemSelection thumbSelection;   // The selected items. Usually just the focused one.
    double thumbScrollY = 0.0;
    std::array<ThumbGpuSlot, THUMB_GPU_SLOTS> thumbGpuSlots{};
    std::unordered_map<size_t, uint32_t> thumbFileToSlot;
    std::unordered_set<size_t> thumbFailedIndices;
    size_t lastClickedThumb = static_cast<size_t>(-1);
    std::chrono::steady_clock::time_point lastClickTime{};

    // Hover-to-play video (silent) and audio (synced waveOut + flowing FFT waveform) preview controller.
    HoverPreviewPlayer hoverPreview;

    int imageWidth = 0;
    int imageHeight = 0;
    bool shown = false;
    bool needsRender = true;
    bool closeRequested = false;
    bool fullscreen = false;
    bool blackBackground = false;
    ViewSizeMode viewSizeMode = ViewSizeMode::Fit80;
    bool suppressResizeRender = false;
    int pendingThumbMoveX = 0;
    int pendingThumbMoveY = 0;
    int pendingThumbPage = 0;
    bool pendingThumbExtend = false;  // Shift is held: extend the selection instead of moving it.
    bool pendingThumbHome = false;
    bool pendingThumbEnd = false;
    double pendingThumbScrollDelta = 0.0;
    MonitorBounds fullscreenMonitor;
    FolderIndex folderIndex;
    FolderWatcher folderWatcher;
    ImagePrefetcher prefetcher;
    ThumbCache thumbCache;

    // -------------------------------------------------------------------------
    // Inline trivial accessors & helpers
    // -------------------------------------------------------------------------
    bool hasPendingCommands() const {
        return !pendingCommands.empty() ||
                pendingThumbMoveX != 0 || pendingThumbMoveY != 0 ||
                pendingThumbPage != 0 || pendingThumbHome || pendingThumbEnd ||
                pendingThumbScrollDelta != 0.0;
    }

    WindowSlot& active() { return slots[activeSlot]; }
    const WindowSlot& active() const { return slots[activeSlot]; }
    WindowSlot& standby() { return slots[1 - activeSlot]; }
    GLFWwindow* activeWindow() const { return slots[activeSlot].window; }

    bool isThumbDirectory(const size_t idx) const {
        return idx < thumbDirCount && idx < thumbFiles.size();
    }

    bool hasParentFolder() const {
        const std::filesystem::path curDir = activeFolderPath();
        if (curDir.empty()) return false;
        const std::filesystem::path parent = stripTrailingSeparators(curDir.parent_path());
        return !parent.empty() && !pathsEqual(parent, curDir);
    }

    void resetCursorIdle(const bool unhide = true) {
        windowHost.resetCursorIdle(activeSlot, unhide);
    }

    void updateCursorAutoHide() {
        windowHost.updateCursorAutoHide(
                activeSlot, !thumbnailMode && !overlays.blocksCursorAutoHide(*this));
    }

    bool useMonitorBackdropWindow() const {
        return !thumbnailMode && !showingEmptyMessage && (fullscreen || blackBackground);
    }

    int effectiveImageWidth() const {
        return (viewRotationQuad % 2 != 0) ? imageHeight : imageWidth;
    }

    int effectiveImageHeight() const {
        return (viewRotationQuad % 2 != 0) ? imageWidth : imageHeight;
    }

    bool isImageZoomed() const {
        return !thumbnailMode && !showingEmptyMessage && hasLoadedImage && zoomLevel > 1.001;
    }

    bool isSelectedThumbRendering() const {
        return thumbnailMode &&
               thumbSelected < thumbFiles.size() &&
               thumbFileToSlot.find(thumbSelected) == thumbFileToSlot.end() &&
               thumbFailedIndices.find(thumbSelected) == thumbFailedIndices.end();
    }

    bool hasActiveToast() const {
        return overlays.toast.isActive();
    }

    float currentDpiScale() const {
        return windowHost.windowDpiScale(activeSlot);
    }

    void setLayoutManager(std::unique_ptr<LayoutManager> lm) {
        layoutManager = std::move(lm);
        if (layoutManager != nullptr) layoutManager->invalidate();
    }

    LayoutManager* getLayoutManager() const {
        return layoutManager.get();
    }

    void performLayout(const int fbWidth, const int fbHeight) {
        if (layoutManager == nullptr) return;
        LayoutContext ctx;
        ctx.bounds = {0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight)};
        ctx.dpiScale = currentDpiScale();
        ctx.theme = &explorerTheme;
        ctx.font = &uiFontForWindow();
        layoutManager->layout(ctx);
    }

    UiFontAtlas& uiFontForWindow() {
        return shared->getOrCreateUiFont(currentDpiScale()).atlas;
    }

    int getOrLoadNavIconLayer(const platform::NavNode& node) {
        return shared != nullptr ? shared->getOrLoadNavIconLayer(node) : -1;
    }

    WindowRect currentWindowRect() const {
        WindowRect r{};
        if (activeWindow() == nullptr) return r;
        glfwGetWindowPos(activeWindow(), &r.x, &r.y);
        windowHost.getClientSize(activeSlot, r.width, r.height);
        return r;
    }

    // -------------------------------------------------------------------------
    // IUiWindowHost implementation (decouples src/ui/ overlays from ExplorerWindow)
    // -------------------------------------------------------------------------
    const Theme& uiTheme() const override { return explorerTheme; }
    float uiDpiScale() const override { return currentDpiScale(); }
    UiFontAtlas& uiFontAtlas() override { return uiFontForWindow(); }
    GLFWwindow* uiNativeWindow() const override { return activeWindow(); }
    void markUiDirty() override { uiDirty = true; needsRender = true; }
    void setUiCursorShape(const platform::CursorShape shape) override {
        windowHost.setCursorShape(activeSlot, shape);
    }
    bool isModalActive() const override { return modals.isActive(); }
    ModalDialogState& modalState() override { return modals.state(); }
    const ModalDialogState& modalState() const override { return modals.state(); }
    ModalDialogLayout& modalLayout() override { return modals.layout(); }
    void clearModalLayout() override { modals.clearLayout(); }
    void tryConfirmActiveModal() override { modals.tryConfirmActiveModal(); }
    void dismissToast() override { modals.dismissToast(); }
    void toastAreaBounds(
            const int uiW, const float dpi, float& outLeft, float& outRight, float& outBottomMargin) const override {
        outLeft = (thumbnailMode && explorerChromeVisible && explorerRegions.gridRect.valid())
                ? explorerRegions.gridRect.x0
                : 0.0f;
        outRight = (thumbnailMode && explorerChromeVisible && explorerRegions.gridRect.valid())
                ? explorerRegions.gridRect.x1
                : static_cast<float>(uiW);
        outBottomMargin = (thumbnailMode && explorerChromeVisible && controls.statusBar.bounds().valid())
                ? (controls.statusBar.bounds().height() + 18.0f * dpi)
                : (22.0f * dpi);
    }
    void contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const override {
        modals.contextMenuUiBounds(outOffX, outOffY, outW, outH);
    }
    void closeContextMenu() override { modals.closeContextMenu(); }
    void invokeContextMenuAction(const int actionId) override {
        commands.executeContextMenuAction(static_cast<ExplorerContextAction>(actionId));
    }

    // -------------------------------------------------------------------------
    // Window core: view-mode dispatch, active path/title, theme & lifecycle (src/explorer/explorer_window.cpp)
    // -------------------------------------------------------------------------
    IViewMode& activeViewMode();
    const IViewMode& activeViewMode() const;
    std::filesystem::path activeContextPath() const;
    std::filesystem::path activeContextFilePath() const;
    std::filesystem::path activeFolderPath() const;
    std::string buildPinnedHudText();
    void handleExternalFolderChange();
    void handleDisplayChanged();
    void updateWindowTitle(const std::filesystem::path& filePath);
    void refreshSystemTheme();
    void destroy();

    bool hasActiveAsyncWork() const {
        return modals.hasActiveProgressTask() || filters.hasAsyncJob();
    }

    // -------------------------------------------------------------------------
    // Metadata window (src/explorer_window.cpp)
    // -------------------------------------------------------------------------
    void buildMetadataTitleAndText(std::string& outTitle, std::string& outText) const;
    void refreshMetadataWindow();
    void openMetadataWindow();
    void closeMetadataWindow();
    void toggleMetadataWindow();
};

// Registers all GLFW input/window callbacks for a ExplorerWindow window slot (src/explorer_input.cpp).
void attachViewerGlfwCallbacks(GLFWwindow* window);

inline void showUserMessage(const std::string& message, const bool isError) {
    const bool wroteConsole = platform::writeConsole(message);
    if (!wroteConsole) {
        platform::showMessageDialog(nullptr, "epsydo", message, isError);
    }
}
