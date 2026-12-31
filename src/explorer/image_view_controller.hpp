#pragma once

#include "explorer/app_types.hpp"
#include "media/image_io.hpp"

#include <filesystem>
#include <string>
#include <unordered_set>

struct ExplorerWindow;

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
