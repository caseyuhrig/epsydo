#pragma once

#include "core/folder_index.hpp"
#include "core/settings.hpp"
#include "explorer/explorer_types.hpp"
#include "explorer/image_view_controller.hpp"
#include "explorer/shell_nav_store.hpp"
#include "gfx/filament_runtime.hpp"
#include "media/image_io.hpp"
#include "media/media_art.hpp"
#include "media/media_metadata_cache.hpp"

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

namespace filament {
class Material;
}  // namespace filament

struct ExplorerWindow;

struct ExplorerStartupTarget {
    bool isDirectory = false;
    bool launchedIntoExplorer = false;
    std::filesystem::path path;
    LoadedImage image;
    std::vector<std::filesystem::path> folderDirs;
    std::vector<std::filesystem::path> folderAllFiles;
};

struct PendingTearOff {
    WindowId sourceId = INVALID_WINDOW_ID;
    size_t tabIndex = 0;
    ExplorerTab tab;
    WindowRect rect{};
    int grabX = 60;
    int grabY = 20;
    int thumbCellSize = 216;
    int navPaneWidthDip = 232;
    bool chromeVisible = true;
    bool captionsVisible = true;
    bool galleryMode = false;
    bool useMoviePosters = false;
    bool onlineMediaArt = true;
    FolderSortOrder sortOrder = FolderSortOrder::LastModified;
    bool sortAscending = false;
};

struct PendingDock {
    WindowId sourceId = INVALID_WINDOW_ID;
    WindowId targetId = INVALID_WINDOW_ID;
    int targetClientX = 0;
    int targetClientY = 0;
    bool continueDragging = false;
};

struct PendingOpenImage {
    WindowId sourceId = INVALID_WINDOW_ID;
    std::filesystem::path imagePath;
    MonitorBounds monitor{};
    FolderSortOrder sortOrder = FolderSortOrder::LastModified;
    bool sortAscending = false;
    int thumbCellSize = 216;
    int navPaneWidthDip = 232;
    bool chromeVisible = true;
    bool captionsVisible = true;
    bool galleryMode = false;
    bool useMoviePosters = false;
    bool onlineMediaArt = true;
    std::optional<ViewSizeMode> initialViewSizeMode;
    bool startSlideshow = false;
};

struct PendingNewExplorerWindow {
    WindowId sourceId = INVALID_WINDOW_ID;
    std::filesystem::path directory;
    MonitorBounds monitor{};
};

// Application-level coordinator for the File Explorer & Image Viewer.
// Composes the reusable FilamentRuntime (Vulkan engine, UI material, font/icon atlases),
// ShellNavStore, MediaMetadataCache, MediaArtService, Explorer-specific GPU materials,
// and the multi-window lifecycle (tab tear-off, cross-window docking, and main loop).
class ExplorerApp {
public:
    ExplorerApp() = default;
    ~ExplorerApp();
    ExplorerApp(const ExplorerApp&) = delete;
    ExplorerApp& operator=(const ExplorerApp&) = delete;

    // Shared layered runtimes & caches
    FilamentRuntime gfx;
    ShellNavStore navStore;
    MediaMetadataCache mediaCache;
    media_art::MediaArtService mediaArt;

    // Explorer-specific Filament materials (built on gfx.engine)
    filament::Material* imageMaterial = nullptr;
    filament::Material* thumbMaterial = nullptr;
    filament::Material* starMaterial = nullptr;

    // Multi-window registry & pending cross-window requests
    WindowId nextWindowId = 1;
    std::vector<std::unique_ptr<ExplorerWindow>> windows;
    std::unique_ptr<ExplorerWindow> spareWindow;
    std::optional<PendingTearOff> pendingTearOff;
    std::optional<PendingDock> pendingDock;
    std::optional<PendingOpenImage> pendingOpenImage;
    std::optional<PendingNewExplorerWindow> pendingNewExplorer;

    // Global audio hover-preview volume (0..100), persisted to [app] in settings.ini.
    int audioHoverVolume = SettingsConfig::kDefaultAudioHoverVolume;
    bool audioHoverVolumeDirty = false;
    std::chrono::steady_clock::time_point audioHoverVolumeChangedAt{};

    void setAudioHoverVolume(int volumePercent);
    void flushAudioHoverVolumeIfDue(bool force = false);

    WindowId allocateWindowId() { return nextWindowId++; }
    ExplorerWindow* findWindow(WindowId id) const;

    void init();
    void ensureUiSharedInitialized(float dpi);
    void removePinnedNavNode(const platform::NavNode& target);
    void run(ExplorerStartupTarget target);
    void destroy();

private:
    bool tryFindDockTarget(
            ExplorerWindow& dragging,
            int screenX, int screenY,
            WindowId& outTargetId,
            int& outClientX, int& outClientY);
    void dockWindowIntoTarget(PendingDock&& req);
    std::unique_ptr<ExplorerWindow> createWindow(
            const WindowRect& initialRect,
            const AppSettings& savedSettings,
            bool launchedIntoExplorer);
    void spawnTornOffWindow(PendingTearOff&& req);
    void spawnImageViewerWindow(PendingOpenImage&& req);
    void spawnExplorerWindow(PendingNewExplorerWindow&& req);
    void tickWindow(ExplorerWindow& app);
};
