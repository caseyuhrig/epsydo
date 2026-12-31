#pragma once

#include "explorer/explorer_types.hpp"
#include "media/image_io.hpp"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <unordered_set>

struct ExplorerWindow;

enum class ViewSizeMode {
    Fit80,       // Scale up or down maintaining aspect ratio to fill 80% of monitor (default)
    Fullscreen,  // Monitor-sized borderless fullscreen'ish mode with transparent margins
    Actual,      // Normal 1:1 pixel size (clamped to monitor if larger)
};

// Sizes the image window according to ViewSizeMode:
//   Fit80  - scales up or down preserving aspect ratio to fill 80% of the monitor
//   Actual - 1:1 native pixel size (scaled down only if larger than the monitor)
inline WindowRect windowRectForImage(
        const int contentWidth, const int contentHeight,
        const MonitorBounds& monitor, const ViewSizeMode mode) {
    const int safeW = std::max(1, contentWidth);
    const int safeH = std::max(1, contentHeight);
    int targetWidth = safeW;
    int targetHeight = safeH;

    if (mode == ViewSizeMode::Fit80) {
        const double maxWidth = monitor.width * MAX_FIT_SCREEN_FRACTION;
        const double maxHeight = monitor.height * MAX_FIT_SCREEN_FRACTION;
        const double scale = std::min(maxWidth / safeW, maxHeight / safeH);
        targetWidth = static_cast<int>(std::lround(safeW * scale));
        targetHeight = static_cast<int>(std::lround(safeH * scale));
    } else if (safeW > monitor.width || safeH > monitor.height) {
        const double scale = std::min(
                static_cast<double>(monitor.width) / safeW,
                static_cast<double>(monitor.height) / safeH);
        targetWidth = static_cast<int>(std::lround(safeW * scale));
        targetHeight = static_cast<int>(std::lround(safeH * scale));
    }

    targetWidth = std::max(MIN_WINDOW_SIZE, targetWidth);
    targetHeight = std::max(MIN_WINDOW_SIZE, targetHeight);

    WindowRect rect;
    rect.width = targetWidth;
    rect.height = targetHeight;
    rect.x = monitor.x + (monitor.width - rect.width) / 2;
    rect.y = monitor.y + (monitor.height - rect.height) / 2;
    return rect;
}

// Handles Image View presentation: loading, viewport transforms (zoom/pan/rotate/flip),
// slideshow, animation playback, HUD overlay, black-background & view-size modes,
// and image/favorite folder navigation for an ExplorerWindow.
class ImageViewController {
public:
    explicit ImageViewController(ExplorerWindow& win) : win_(win) {}

    void resetTransform();
    bool selectFolderIndexByPath(const std::filesystem::path& path);
    void stopSlideshow(bool notify = false);
    void rebuildSlideshowOrder();
    void toggleSlideshow();
    void setSlideshowInterval(int ms);
    void toggleSlideshowShuffle();
    void advanceSlideshowIfDue();
    void advanceAnimationIfDue();
    void toggleAnimPause();
    void stepAnimationFrame(int delta);
    void activeViewportSize(int fbWidth, int fbHeight, int& vpLeft, int& vpTop, int& vpW, int& vpH) const;
    void clampPan(int vpW, int vpH);
    void applyQuadTransform(int vpW, int vpH);
    void zoomAt(double factor, double clientX, double clientY);
    void resetZoom();
    void applyTransformChange(bool dimsChanged);
    void rotate(int deltaQuad);
    void flip(bool horizontal);
    void toggleHudPinned();
    void updateHudOverlay(int vpW, int vpH);
    void toggleBlackBackground();
    PixelRect fittedRectInMonitor() const;
    void uploadDecodedImage(LoadedImage& decoded, const std::string& label, bool resizeWindow);
    bool loadImage(const std::filesystem::path& filePath, bool resizeWindow, bool updateFolderIndex);
    void navigateFavorite(int delta);
    void navigateFolder(int delta);
    void showEmptyFolderMessage();
    bool loadNextNonPendingImage(const std::unordered_set<std::string>& pendingKeys);
    void setViewSizeMode(ViewSizeMode targetMode);
    void cycleViewSizeMode();

private:
    ExplorerWindow& win_;
};
