#pragma once

#include "explorer/app_types.hpp"
#include "core/folder_index.hpp"
#include "media/media_art.hpp"
#include "core/settings.hpp"
#include "ui/ui_font.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace filament {
class Engine;
class Material;
class Texture;
}  // namespace filament

struct ExplorerWindow;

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

struct SharedRuntime {
    SharedRuntime() = default;
    ~SharedRuntime();
    SharedRuntime(const SharedRuntime&) = delete;
    SharedRuntime& operator=(const SharedRuntime&) = delete;

    filament::Engine* engine = nullptr;
    filament::Material* imageMaterial = nullptr;
    filament::Material* thumbMaterial = nullptr;
    filament::Material* starMaterial = nullptr;
    filament::Material* hudMaterial = nullptr;
    filament::Material* uiMaterial = nullptr;

    // Per-DPI Cobbletext UI font atlas cache & Windows Shell icon array texture.
    struct DpiFontEntry {
        UiFontAtlas atlas;
        filament::Texture* texture = nullptr;
        uint32_t textureWidth = 0;
        uint32_t textureHeight = 0;
        uint64_t uploadedGen = 0;
        float dpi = 1.0f;
    };
    std::unordered_map<int, DpiFontEntry> uiFontsByDpi;
    std::vector<filament::Texture*> retiredUiFontTextures;

    static int quantizeUiDpi(const float dpi) {
        return static_cast<int>(std::lround(std::clamp(dpi, 0.5f, 4.0f) * 100.0f));
    }

    filament::Texture* uiIconArrayTexture = nullptr;
    std::unordered_map<std::string, int> navIconKeyToLayer;
    int nextUiIconLayer = 0;
    int defaultFolderIconLayer = -1;
    std::vector<NavTreeItem> templateNavRoots;
    bool navInitialized = false;
    static constexpr size_t MAX_METADATA_CACHE_ENTRIES = 50000;
    std::unordered_map<std::string, float> aspectRatioCache;
    std::unordered_map<std::string, uint16_t> colorMaskCache;
    std::unordered_map<std::string, std::string> mediaTitleCache;

    void cacheAspectRatio(const std::string& key, const float ar) {
        if (key.empty()) return;
        if (aspectRatioCache.size() >= MAX_METADATA_CACHE_ENTRIES &&
            aspectRatioCache.find(key) == aspectRatioCache.end()) {
            aspectRatioCache.clear();
        }
        aspectRatioCache[key] = ar;
    }

    void cacheColorMask(const std::string& key, const uint16_t mask) {
        if (key.empty() || mask == 0) return;
        if (colorMaskCache.size() >= MAX_METADATA_CACHE_ENTRIES &&
            colorMaskCache.find(key) == colorMaskCache.end()) {
            colorMaskCache.clear();
        }
        colorMaskCache[key] = mask;
    }

    void cacheMediaTitle(const std::string& cacheKey, const std::string& officialTitle) {
        if (cacheKey.empty() || officialTitle.empty()) return;
        if (mediaTitleCache.size() >= MAX_METADATA_CACHE_ENTRIES &&
            mediaTitleCache.find(cacheKey) == mediaTitleCache.end()) {
            mediaTitleCache.clear();
        }
        mediaTitleCache[cacheKey] = officialTitle;
    }

    WindowId nextWindowId = 1;
    std::vector<std::unique_ptr<ExplorerWindow>> windows;
    std::unique_ptr<ExplorerWindow> spareWindow;
    std::optional<PendingTearOff> pendingTearOff;
    std::optional<PendingDock> pendingDock;
    std::optional<PendingOpenImage> pendingOpenImage;
    std::optional<PendingNewExplorerWindow> pendingNewExplorer;

    // Global audio hover-preview volume (0..100), loaded from [app] in settings.ini.
    int audioHoverVolume = SettingsConfig::kDefaultAudioHoverVolume;
    bool audioHoverVolumeDirty = false;
    std::chrono::steady_clock::time_point audioHoverVolumeChangedAt{};

    // Non-blocking background media artwork lookup & compositing service (TMDB + TVmaze).
    media_art::MediaArtService mediaArt;

    void setAudioHoverVolume(int volumePercent);
    void flushAudioHoverVolumeIfDue(bool force = false);

    WindowId allocateWindowId() { return nextWindowId++; }
    ExplorerWindow* findWindow(WindowId id) const;

    void initEngineAndMaterials();
    int uploadUiIconRgba(const std::string& key, const platform::RgbaBitmap& bmp);
    int getOrLoadNavIconLayer(const platform::NavNode& node);
    int getOrLoadFolderIconLayer(const std::filesystem::path& dir);
    void ensureTemplateNavTreeLoaded();
    void removePinnedNavNode(const platform::NavNode& target);
    void ensureUiSharedInitialized(float dpi);
    DpiFontEntry& getOrCreateUiFont(float dpi);
    void syncUiFontEntryTexture(DpiFontEntry& entry);
    void destroy();
};
