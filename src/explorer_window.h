#pragma once

#include "app_types.h"
#include "explorer_context_menu.h"
#include "explorer_theme.h"
#include "explorer_ui.h"
#include "favorites.h"
#include "filament_helpers.h"
#include "folder_index.h"
#include "folder_watcher.h"
#include "image_io.h"
#include "image_prefetcher.h"
#include "item_selection.h"
#include "media_decode.h"
#include "modal_dialog.h"
#include "platform.h"
#include "progress_task.h"
#include "shared_runtime.h"
#include "thumb_cache.h"
#include "toast_overlay.h"
#include "ui_font.h"
#include "ui_menu.h"
#include "ui_text_input.h"
#include "view_mode.h"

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

// How a click or key press changes the selection in Explorer View.
enum class SelectMode {
    Only,       // Click: just this item.
    Toggle,     // Ctrl+click: add or remove it.
    Range,      // Shift+click: from the last clicked item to this one.
    AddRange,   // Ctrl+Shift+click: add that range to the selection.
    FocusOnly,  // Move the focus and leave the selection alone.
};

// What a delete did. Items that were canceled before they started are not counted.
struct DeleteResult {
    std::vector<std::filesystem::path> deleted;
    size_t recycled = 0;
    size_t permanent = 0;
    size_t failed = 0;
    size_t keptNoRecycleBin = 0;  // Could not be recycled, and the user chose to keep them.
    bool cancelled = false;
};

struct ExplorerWindow {
    ExplorerWindow() = default;
    ~ExplorerWindow() { destroy(); }
    ExplorerWindow(const ExplorerWindow&) = delete;
    ExplorerWindow& operator=(const ExplorerWindow&) = delete;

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

    // HUD pinned status overlay rendering resources.
    filament::MaterialInstance* hudMaterialInstance = nullptr;
    filament::Texture* hudTexture = nullptr;
    DynamicRenderableMesh<QuadVertex, uint16_t> hudMesh;
    bool hudPinned = false;
    std::string lastRenderedHudText;
    int lastHudPillW = 0;
    int lastHudVpW = 0;
    int lastHudVpH = 0;
    float lastHudOpacity = -1.0f;

    // Styled Vulkan toast notification state.
    static constexpr int64_t TOAST_FADE_IN_MS = 220;
    static constexpr int64_t TOAST_FADE_OUT_MS = 260;
    std::string toastTitle;
    std::string toastMessage;
    ModalTone toastTone = ModalTone::Info;
    bool toastActive = false;
    int64_t toastElapsedMs = 0;
    int64_t toastHoldMs = 2000;
    std::chrono::steady_clock::time_point toastLastTick{};
    ToastLayout toastLayout{};
    bool toastHovered = false;
    bool toastCloseHovered = false;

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

    // Animated GIF / WebP playback state.
    std::optional<LoadedAnimation> activeAnimation;
    size_t animFrameIndex = 0;
    bool animPaused = false;
    std::chrono::steady_clock::time_point nextAnimFrameTime{};

    // Slideshow state.
    bool slideshowActive = false;
    int slideshowIntervalMs = 4000;
    bool slideshowShuffle = false;
    std::chrono::steady_clock::time_point nextSlideshowTime{};
    std::vector<std::filesystem::path> slideshowOrder;
    size_t slideshowPos = 0;

    // Explorer UI overlay rendering resources.
    ExplorerTheme explorerTheme;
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
    ExplorerDropdownKind openDropdown = ExplorerDropdownKind::None;
    ExplorerFilterType thumbFilterType = ExplorerFilterType::All;
    ExplorerOrientationFilter thumbFilterOrient = ExplorerOrientationFilter::Any;
    int thumbFilterColor = 0;  // 0 = Any, 1..9 = swatch index
    UiTextInput searchInput;
    bool searchFocused = false;
    bool searchDragSelecting = false;
    bool ignoreNextSearchSlash = false;
    std::chrono::steady_clock::time_point searchCaretEpoch{};
    bool lastSearchCaretVisible = true;
    bool similarReviewActive = false;
    std::vector<std::filesystem::path> similarGroupedPaths;
    size_t similarGroupCount = 0;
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
    bool modalActive = false;
    ModalDialogState modalState;
    ModalDialogLayout modalLayout;
    std::function<std::string(const std::string&)> modalValidator;
    using ModalCompleteFn = std::function<void(bool accepted, std::string inputText, bool checkboxChecked)>;
    ModalCompleteFn modalOnComplete;
    std::chrono::steady_clock::time_point modalCaretEpoch{};
    bool lastModalCaretVisible = true;
    std::unique_ptr<ActiveProgressTask> activeProgressTask;
    UiMenu contextMenu;
    std::vector<std::filesystem::path> contextMenuPaths;
    std::filesystem::path contextMenuFolderTarget;
    bool contextMenuSingleIsFolder = false;
    bool contextMenuFromNavOrBreadcrumb = false;

    struct AsyncFilterJob {
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        std::mutex mutex;
        std::vector<std::pair<std::string, uint16_t>> colorResults;
        std::vector<std::pair<std::string, float>> aspectResults;
        std::thread worker;
        std::chrono::steady_clock::time_point lastRefresh{};
        bool dirtySinceRefresh = false;

        ~AsyncFilterJob() {
            cancel.store(true, std::memory_order_relaxed);
            if (worker.joinable()) worker.join();
        }
    };
    std::unique_ptr<AsyncFilterJob> asyncFilterJob;
    bool navInitialized = false;
    std::vector<ExplorerTab> explorerTabs;
    size_t activeTabIndex = 0;
    std::vector<NavTreeItem> navRoots;
    ExplorerRegions explorerRegions;
    ExplorerUiState explorerState;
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
    bool thumbFavoritesOnly = false;
    bool pendingDoubleClickOpen = false;

    // Active background transfer/scan state.
    bool transferInProgress = false;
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

    // Hover-to-play video (silent) and audio (synced waveOut + flowing FFT waveform) preview state.
    std::unique_ptr<media::MediaPreviewStream> hoverPreviewStream;
    std::vector<uint8_t> videoPreviewFrameScratch;
    bool videoPreviewPending = false;
    bool videoPreviewActive = false;
    bool videoPreviewHasFrame = false;
    bool videoPreviewIsAudio = false;
    size_t videoPreviewFileIndex = SIZE_MAX;
    std::filesystem::path videoPreviewPath;
    std::chrono::steady_clock::time_point videoHoverStartTime{};
    int videoPreviewW = 0;
    int videoPreviewH = 0;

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
    FavoritesStore favorites;
    uint64_t favoritesMutationGen = 0;
    std::chrono::steady_clock::time_point lastFavoritesPollTime{};
    mutable std::filesystem::path cachedHasFavDir;
    mutable uint64_t cachedHasFavGen = UINT64_MAX;
    mutable bool cachedHasFavResult = false;

    // -------------------------------------------------------------------------
    // Inline trivial accessors & helpers
    // -------------------------------------------------------------------------
    void invalidateFavoritesCache() { favoritesMutationGen++; }

    void reloadFavoritesIfChanged() {
        if (favorites.reloadIfChanged()) {
            invalidateFavoritesCache();
        }
    }

    void enqueueCommand(const WindowCommandKind kind) {
        enqueueCommand(WindowCommand::simple(kind));
    }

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
                activeSlot, !thumbnailMode && !modalActive && !toastHovered && !contextMenu.isOpen());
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
        return toastActive && (!toastTitle.empty() || !toastMessage.empty());
    }

    bool hasFavoritesInFolder() const {
        return hasFavoritesInFolder(activeFolderPath());
    }

    float currentDpiScale() const {
        return windowHost.windowDpiScale(activeSlot);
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
    // Polymorphic view mode dispatch (implemented in explorer_image.cpp / explorer_grid.cpp)
    // -------------------------------------------------------------------------
    IViewMode& activeViewMode();
    const IViewMode& activeViewMode() const;

    // -------------------------------------------------------------------------
    // Lifecycle, rendering & image view (src/explorer_image.cpp)
    // -------------------------------------------------------------------------
    std::filesystem::path activeContextPath() const;
    std::filesystem::path activeContextFilePath() const;
    std::optional<size_t> activeThumbIndex() const;   // The item that Rename, Copy, etc. act on. None if nothing is selected.
    std::filesystem::path focusedThumbPath() const;   // Empty if the folder is empty.
    std::filesystem::path activeFolderPath() const;
    void updateWindowTitle(const std::filesystem::path& filePath);
    void resetImageTransform();
    bool selectFolderIndexByPath(const std::filesystem::path& path);
    void stopSlideshow(bool notify = false);
    void rebuildSlideshowOrder();
    void toggleSlideshow();
    void setSlideshowInterval(int ms);
    void toggleSlideshowShuffle();
    void advanceSlideshowIfDue();
    void uploadAnimationFrame(size_t frameIdx);
    void advanceAnimationIfDue();
    void toggleAnimPause();
    void stepAnimationFrame(int delta);
    void activeImageViewportSize(int fbWidth, int fbHeight, int& vpLeft, int& vpTop, int& vpW, int& vpH) const;
    void clampPan(int vpW, int vpH);
    void applyImageQuadTransform(int vpW, int vpH);
    void zoomImageAt(double factor, double clientX, double clientY);
    void resetZoom();
    void applyTransformChange(bool dimsChanged);
    void rotateImage(int deltaQuad);
    void flipImage(bool horizontal);
    void toggleHudPinned();
    std::string buildPinnedHudText();
    void updateHudOverlay(int vpW, int vpH);
    void applyExplorerRoundedCorners();
    void applyBackgroundClearColors();
    void toggleBlackBackground();
    PixelRect fittedImageRectInMonitor() const;
    void setSceneMode(bool showThumbnails);
    void rebuildStarOverlayMesh(int fbWidth, int fbHeight);
    void updateSlotLayout(WindowSlot& slot, int explicitWidth = 0, int explicitHeight = 0);
    bool renderSlot(WindowSlot& slot, bool waitForPresent = false, bool revealIfFirst = false);
    bool swapToStandby(const WindowRect& targetRect, const std::optional<PixelRect>& targetClip);
    void uploadDecodedImage(LoadedImage& decoded, const std::string& label, bool resizeWindow);
    bool loadImage(const std::filesystem::path& filePath, bool resizeWindow, bool updateFolderIndex);
    void navigateFavorite(int delta);
    void navigateFolder(int delta);
    void handleExternalFolderChange();
    void handleDisplayChanged();
    void toggleFavorite();
    void syncFavoritesToSiblingWindows();
    void pollExternalFavoritesChange(bool force = false);
    bool hasFavoritesInFolder(const std::filesystem::path& activeDir) const;
    std::vector<std::filesystem::path> favoritesInCurrentFolder() const;
    void showEmptyFolderMessage();
    bool loadNextNonPendingImage(const std::unordered_set<std::string>& pendingKeys);
    void setViewSizeMode(ViewSizeMode targetMode);
    void cycleViewSizeMode();
    void destroy();

    // -------------------------------------------------------------------------
    // Explorer, thumbnails, tabs, filters, hover preview, modals & toasts (src/explorer_grid.cpp)
    // -------------------------------------------------------------------------
    void applyFolderSettings(const std::filesystem::path& dirPath);
    void updateFolderSettings(const std::function<void(AppSettings&)>& mutator) const;
    void populateThumbMediaOverlays();
    static platform::ToastSoundKind soundKindForTone(ModalTone tone);
    void showToast(
            const std::string& title,
            const std::string& message = {},
            ModalTone tone = ModalTone::Info,
            int holdMs = 2000,
            bool playChime = true);
    void dismissToast();
    bool isToastAnimating() const;
    void currentToastAnim(float dpi, float& outOpacity, float& outYOffsetPx) const;
    void tickToastTimer();
    void adjustThumbCellSize(int deltaPx);
    void toggleFavoritesFilter();
    void populateThumbAspectRatios(bool probeUncachedImages = false);
    ThumbGridMetrics computeThumbMetrics(int fbWidth, int fbHeight) const;
    int hitTestThumbnail(int clientX, int clientY) const;
    static std::vector<uint8_t> renderThumbPlaceholderRgba(
            int dim, const std::string& label,
            uint8_t bgR, uint8_t bgG, uint8_t bgB,
            uint8_t borderR, uint8_t borderG, uint8_t borderB,
            uint8_t textR, uint8_t textG, uint8_t textB);
    void uploadThumbPlaceholderLayer(uint32_t layer, const std::vector<uint8_t>& rgba);
    void ensureThumbResourcesInitialized();
    static WindowRect defaultExplorerWindowRect(const MonitorBounds& monitor);
    void syncUiFontTextureIfNeeded();
    void ensureNavTreeLoaded();
    NavTreeItem* findNavTreeItem(std::vector<NavTreeItem>& items, uint64_t nodeId);
    void flattenNavTree(
            const std::vector<NavTreeItem>& items,
            const std::filesystem::path& activeDir,
            std::vector<ExplorerNavRow>& out);
    static std::vector<ExplorerBreadcrumb> buildBreadcrumbsForPath(const std::filesystem::path& dirPath);
    static std::string folderDisplayName(const std::filesystem::path& dirPath);
    void ensureUiResourcesInitialized();
    void syncActiveTabState(const std::filesystem::path& dir);
    const std::string& cachedThumbFilenameUtf8(size_t idx);
    void prepareExplorerStateAndRegions(int fbWidth, int fbHeight);
    void tryConfirmActiveModal();
    void openModalDialog(
            ModalDialogConfig cfg,
            std::function<std::string(const std::string&)> validator = nullptr,
            ModalCompleteFn onComplete = nullptr);
    void openConfirmModal(
            ModalTone tone,
            const std::string& title,
            const std::string& message,
            const std::string& confirmLabel,
            const std::string& cancelLabel = "Cancel",
            std::function<void(bool accepted)> onComplete = nullptr);
    void openInputModal(
            ModalTone tone,
            const std::string& title,
            const std::string& message,
            const std::string& initialValue,
            bool selectStemOnly,
            const std::string& confirmLabel,
            std::function<std::string(const std::string&)> validator = nullptr,
            std::function<void(std::optional<std::string>)> onComplete = nullptr);
    ProgressModalHost makeProgressModalHost(
            ModalTone tone,
            const std::string& title,
            const std::string& initialStatus);
    void startProgressTask(
            ModalTone tone,
            const std::string& title,
            const std::string& initialStatus,
            size_t totalCount,
            ActiveProgressTask::WorkerFn workerFn,
            ActiveProgressTask::TickFn onTick,
            ActiveProgressTask::CompleteFn onComplete,
            int showAfterMs = 0);
    void tickActiveModalAndTasks();
    bool hasActiveAsyncWork() const {
        return activeProgressTask != nullptr || asyncFilterJob != nullptr;
    }
    void rebuildExplorerUiMesh(int fbWidth, int fbHeight, bool alreadyPrepared = false);
    void ensureSelectedThumbVisible(int fbWidth, int fbHeight);
    bool allVisibleThumbsReady(int fbWidth, int fbHeight) const;
    void preloadVisibleThumbsBeforePresent(int fbWidth, int fbHeight, int maxWaitMs);
    void scheduleVisibleThumbnails(int fbWidth, int fbHeight);
    void invalidateFolderThumbForDir(const std::filesystem::path& dirPath);
    bool pollAndUploadCompletedThumbs();
    void stopVideoPreview();
    void updateVideoHoverTarget(int hitIndex);
    void tickVideoPreview();
    void scrollNavToThumbTop(float desiredThumbY0);
    void scrollGridToThumbTop(float desiredThumbY0);
    void rebuildThumbGridMesh(int fbWidth, int fbHeight);
    static bool filenameMatchesQuery(const std::filesystem::path& p, const std::string& lowerQuery);
    static bool isAnimatedCandidateExtension(const std::filesystem::path& p);
    void ensureOrientationsCachedForFolder();
    void ensureColorMasksCachedForFolder();
    void cancelAsyncFilterJob();
    void pollAsyncFilterJob();
    void applyActiveFiltersAndRefresh(bool resetScroll = true);
    void clearAllFilters(bool refresh = true);
    void syncThumbFilesFromFolderIndex(
            const std::optional<std::filesystem::path>& focusPath = std::nullopt,
            size_t fallbackIndex = 0);
    void applySortOrder(FolderSortOrder order, std::optional<bool> ascending = std::nullopt);
    void applySortDirection(bool ascending);
    void cycleSortOrder();
    void navigateThumbnailDirectory(
            const std::filesystem::path& dirPath,
            const std::optional<std::filesystem::path>& focusChildPath = std::nullopt,
            bool recordHistory = true,
            std::optional<double> restoreScrollY = std::nullopt,
            int maxPreloadMs = 380);
    void navigateBackInTab();
    void navigateForwardInTab();
    void openNewExplorerTab(const std::filesystem::path& dirPath);
    void openFolderInNewWindow(const std::filesystem::path& dirPath);
    void switchExplorerTab(size_t idx);
    void closeExplorerTab(size_t idx, int maxPreloadMs = 380);
    void cancelTabDrag();
    void detachTabToNewWindow(size_t idx, float clientDropX, float clientDropY);
    void toggleExplorerChrome();
    void toggleThumbCaptions();
    void setThumbGalleryMode(bool enabled);
    void setOnlineMediaArt(bool enabled);
    void setUseMoviePosters(bool enabled);
    void promptTmdbApiKey();
    void scheduleMediaArtForCurrentFolder();
    void setThumbCellSizePreset(int px);
    void closeDropdown();
    void setOpenDropdown(ExplorerDropdownKind kind);
    void closeContextMenu();
    void contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const;
    void toggleExplorerMaximize();
    void refreshSystemTheme();
    void refreshCurrentFolder();
    void navigateToParentFolder();
    void enterThumbnailMode();
    void exitThumbnailModeAndOpenSelected(
            bool toggledByKey = false,
            std::optional<ViewSizeMode> initialViewSizeMode = std::nullopt,
            bool startSlideshow = false);
    void selectThumbnailIndex(size_t newIndex, bool scrollToShow, SelectMode mode = SelectMode::Only);
    void selectAllThumbnails();
    void clearThumbSelection();
    void handleThumbNavigation();
    void openDirectoryInThumbnails(const std::filesystem::path& dirPath);

    // -------------------------------------------------------------------------
    // Batch & file operations + metadata window (src/explorer_batch.cpp)
    // -------------------------------------------------------------------------
    void renameCurrentFile();
    void deleteCurrentImage();
    // Asks first, explains any links, and offers to delete what they point to. Then deletes and shows the result.
    void confirmAndDelete(
            const std::vector<std::filesystem::path>& items,
            std::function<void(const DeleteResult&)> onComplete = nullptr);
    // Sends paths to the Recycle Bin without asking. Asks before deleting anything that can't go there for good.
    // Updates favorites, the folder index and the grid.
    void deletePaths(
            const std::vector<std::filesystem::path>& paths,
            const std::string& progressTitle,
            int showProgressAfterMs = 0,
            std::function<void(const DeleteResult&)> onComplete = nullptr);
    void showDeleteResult(
            const DeleteResult& result,
            const std::string& title,
            const std::string& singleName,  // Set to name the one deleted item instead of counting.
            const std::string& singular,
            const std::string& plural);
    void buildMetadataTitleAndText(std::string& outTitle, std::string& outText) const;
    void refreshMetadataWindow();
    void openMetadataWindow();
    void closeMetadataWindow();
    void toggleMetadataWindow();
    void moveFavorites();
    void checkForDuplicates();
    void checkForSimilarImages();
    void extractArchives(const std::vector<std::filesystem::path>& archives, int mode);
    void compressPathsToZip(const std::vector<std::filesystem::path>& sources);

    // -------------------------------------------------------------------------
    // Input, commands, context menu & Explorer actions (src/explorer_input.cpp)
    // -------------------------------------------------------------------------
    void enqueueCommand(WindowCommand cmd);
    void processPendingCommands();
    bool handleSharedViewKey(int key, int action, int mods);
    void handleExplorerDropdownAction(ExplorerMenuAction act);
    void handleExplorerAction(const ExplorerHitResult& hit, bool middleClick);
    void handleDroppedPath(const std::filesystem::path& droppedPath);
    void showContextMenu(int screenX, int screenY);
    void executeContextMenuAction(ExplorerContextAction act);
};

// Registers all GLFW input/window callbacks for a ExplorerWindow window slot (src/explorer_input.cpp).
void attachViewerGlfwCallbacks(GLFWwindow* window);

inline void showUserMessage(const std::string& message, const bool isError) {
    const bool wroteConsole = platform::writeConsole(message);
    if (!wroteConsole) {
        platform::showMessageDialog(nullptr, "epsydo", message, isError);
    }
}
