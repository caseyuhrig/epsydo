#pragma once

#include "explorer/explorer_types.hpp"
#include "explorer/thumb_grid_types.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

struct ExplorerWindow;

// How a click or key press changes the selection in Explorer View.
enum class SelectMode {
    Only,       // Click: just this item.
    Toggle,     // Ctrl+click: add or remove it.
    Range,      // Shift+click: from the last clicked item to this one.
    AddRange,   // Ctrl+Shift+click: add that range to the selection.
    FocusOnly,  // Move the focus and leave the selection alone.
};

// Handles thumbnail grid layout, hit-testing, GPU texture slot scheduling & upload,
// video/audio hover preview coordination, mesh generation, and keyboard/mouse selection
// for an ExplorerWindow.
class ThumbGridController {
public:
    explicit ThumbGridController(ExplorerWindow& win) : win_(win) {}

    void adjustCellSize(int deltaPx);
    void populateAspectRatios(bool probeUncachedImages = false);
    ThumbGridMetrics computeMetrics(int fbWidth, int fbHeight) const;
    int hitTest(int clientX, int clientY) const;
    static std::vector<uint8_t> renderPlaceholderRgba(
            int dim, const std::string& label,
            uint8_t bgR, uint8_t bgG, uint8_t bgB,
            uint8_t borderR, uint8_t borderG, uint8_t borderB,
            uint8_t textR, uint8_t textG, uint8_t textB);
    void uploadPlaceholderLayer(uint32_t layer, const std::vector<uint8_t>& rgba);
    void ensureResourcesInitialized();
    void ensureSelectedVisible(int fbWidth, int fbHeight);
    bool allVisibleReady(int fbWidth, int fbHeight) const;
    void preloadVisibleBeforePresent(int fbWidth, int fbHeight, int maxWaitMs);
    void scheduleVisible(int fbWidth, int fbHeight);
    void invalidateFolderThumbForDir(const std::filesystem::path& dirPath);
    bool pollAndUploadCompleted();
    void stopVideoPreview();
    void updateVideoHoverTarget(int hitIndex);
    void tickVideoPreview();
    void scrollToThumbTop(float desiredThumbY0);
    void rebuildMesh(int fbWidth, int fbHeight);
    std::filesystem::path focusedPath() const;
    std::optional<size_t> activeIndex() const;
    void selectAll();
    void clearSelection();
    void selectIndex(size_t newIndex, bool scrollToShow, SelectMode mode = SelectMode::Only);
    void handleNavigation();

private:
    ExplorerWindow& win_;
};
