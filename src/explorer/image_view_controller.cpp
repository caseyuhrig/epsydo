#include "explorer/image_view_controller.hpp"
#include "explorer/explorer_window.hpp"

#include <filament/Engine.h>
#include <filament/MaterialInstance.h>
#include <filament/Scene.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>
#include <filament/TransformManager.h>
#include <math/mat4.h>
#include <math/vec3.h>

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

using filament::math::float3;
using filament::math::mat4f;

// =============================================================================
// Image View: loading, viewport transforms, zoom/pan, slideshow, HUD & favorites
// =============================================================================

void ImageViewController::resetTransform() {
    win_.zoomLevel = 1.0;
    win_.panPxX = 0.0;
    win_.panPxY = 0.0;
    win_.panningImage = false;
    win_.viewRotationQuad = 0;
    win_.viewFlipH = false;
    win_.viewFlipV = false;
}

bool ImageViewController::selectFolderIndexByPath(const std::filesystem::path& path) {
    if (path.empty()) return false;
    const std::vector<std::filesystem::path> files = win_.folderIndex.allFiles();
    for (size_t i = 0; i < files.size(); i++) {
        if (pathsEqual(files[i], path)) {
            win_.folderIndex.selectIndex(i);
            return true;
        }
    }
    return false;
}

void ImageViewController::stopSlideshow(const bool /*notify*/) {
    win_.slideshow.stop();
}

void ImageViewController::rebuildSlideshowOrder() {
    win_.slideshow.rebuildOrder(win_.folderIndex.allFiles(), win_.currentFilePath);
}

void ImageViewController::toggleSlideshow() {
    if (win_.showingEmptyMessage) return;
    if (win_.slideshow.isActive()) {
        stopSlideshow(true);
        return;
    }
    if (win_.thumbnailMode) {
        if (win_.folderIndex.imageCount() <= 1) {
            win_.modals.showToast("Slideshow Unavailable", "Need at least 2 images in this folder.", ModalTone::Warning);
            return;
        }
        if (win_.thumbSelected >= win_.thumbFiles.size() || win_.isThumbDirectory(win_.thumbSelected) ||
            !FolderIndex::isSupportedImageExtension(win_.thumbFiles[win_.thumbSelected])) {
            bool foundImg = false;
            for (size_t i = win_.thumbDirCount; i < win_.thumbFiles.size(); i++) {
                if (FolderIndex::isSupportedImageExtension(win_.thumbFiles[i])) {
                    win_.thumbGrid.selectIndex(i, false);
                    foundImg = true;
                    break;
                }
            }
            if (!foundImg) {
                const auto allImgs = win_.folderIndex.allFiles();
                if (!allImgs.empty() && win_.runtime != nullptr) {
                    PendingOpenImage req;
                    req.sourceId = win_.windowId;
                    req.imagePath = allImgs.front();
                    req.monitor = (win_.activeWindow() != nullptr) ? monitorForWindow(win_.activeWindow()) : win_.fullscreenMonitor;
                    req.sortOrder = win_.folderIndex.sortOrder();
                    req.sortAscending = win_.folderIndex.sortAscending();
                    req.thumbCellSize = win_.thumbLayout.cellSize;
                    req.navPaneWidthDip = win_.navPaneWidthDip;
                    req.chromeVisible = win_.explorerChromeVisible;
                    req.captionsVisible = win_.thumbCaptionsVisible;
                    req.galleryMode = win_.thumbGalleryMode;
                    req.useMoviePosters = win_.useMoviePosters;
                    req.startSlideshow = true;
                    win_.runtime->pendingOpenImage = std::move(req);
                }
                return;
            }
        }
        win_.nav.exitThumbnailModeAndOpenSelected(false, std::nullopt, true);
        return;
    }
    if (win_.folderIndex.imageCount() <= 1) {
        win_.modals.showToast("Slideshow Unavailable", "Need at least 2 images in this folder.", ModalTone::Warning);
        return;
    }
    win_.slideshow.start(win_.folderIndex.allFiles(), win_.currentFilePath);
    const int secs = std::max(1, win_.slideshow.intervalMs() / 1000);
    log("Slideshow: ON (" + std::to_string(secs) + "s" + (win_.slideshow.isShuffled() ? ", shuffle" : "") + ")");
}

void ImageViewController::setSlideshowInterval(const int ms) {
    win_.slideshow.setIntervalMs(ms);
    const int savedInterval = win_.slideshow.intervalMs();
    win_.nav.updateFolderSettings([savedInterval](AppSettings& s) { s.slideshowIntervalMs = savedInterval; });
    win_.modals.showToast("Slideshow Interval", std::to_string(savedInterval / 1000) + " seconds per image", ModalTone::Info);
}

void ImageViewController::toggleSlideshowShuffle() {
    const bool savedShuffle = win_.slideshow.toggleShuffle();
    if (win_.slideshow.isActive()) {
        rebuildSlideshowOrder();
    }
    win_.nav.updateFolderSettings([savedShuffle](AppSettings& s) { s.slideshowShuffle = savedShuffle; });
    win_.modals.showToast("Slideshow Shuffle", savedShuffle ? "Shuffle enabled" : "Shuffle disabled", ModalTone::Info);
}

void ImageViewController::advanceSlideshowIfDue() {
    if (!win_.slideshow.isActive() || win_.thumbnailMode || win_.showingEmptyMessage || win_.modals.isTransferInProgress()) return;
    if (!win_.slideshow.consumeDueTick()) return;

    if (win_.slideshow.isShuffled()) {
        const auto allFiles = win_.folderIndex.allFiles();
        const size_t maxAttempts = std::max<size_t>(1, std::max(win_.slideshow.orderSize(), allFiles.size()));
        for (size_t attempt = 0; attempt < maxAttempts; attempt++) {
            const auto nextFile = win_.slideshow.nextShuffledPath(allFiles, win_.currentFilePath);
            if (!nextFile.has_value()) return;
            if (selectFolderIndexByPath(*nextFile) && loadImage(*nextFile, !win_.fullscreen, false)) {
                return;
            }
        }
    } else {
        navigateFolder(1);
    }
}

void ImageViewController::advanceAnimationIfDue() {
    if (win_.thumbnailMode || win_.showingEmptyMessage) return;
    if (const AnimationFrame* frame = win_.animPlayer.advanceIfDue();
        frame != nullptr && win_.surface.engine != nullptr && win_.imageTexture != nullptr) {
        win_.imageTexture->setImage(*win_.surface.engine, 0,
                pixelBufferFromVector(std::vector<uint8_t>(frame->rgba),
                        filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
        win_.needsRender = true;
    }
}

void ImageViewController::toggleAnimPause() {
    if (win_.thumbnailMode || win_.showingEmptyMessage) return;
    win_.animPlayer.togglePause();
}

void ImageViewController::stepAnimationFrame(const int delta) {
    if (delta == 0 || win_.thumbnailMode || win_.showingEmptyMessage) return;
    if (const AnimationFrame* frame = win_.animPlayer.stepFrame(delta);
        frame != nullptr && win_.surface.engine != nullptr && win_.imageTexture != nullptr) {
        win_.imageTexture->setImage(*win_.surface.engine, 0,
                pixelBufferFromVector(std::vector<uint8_t>(frame->rgba),
                        filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
        win_.needsRender = true;
    }
}

void ImageViewController::activeViewportSize(const int fbWidth, const int fbHeight, int& vpLeft, int& vpTop, int& vpW, int& vpH) const {
    if (win_.useMonitorBackdropWindow()) {
        if (win_.blackBackground && win_.zoomLevel > 1.001) {
            vpLeft = 0;
            vpTop = 0;
            vpW = std::max(1, win_.fullscreenMonitor.width);
            vpH = std::max(1, win_.fullscreenMonitor.height);
            return;
        }
        const PixelRect fit = fittedRectInMonitor();
        vpLeft = fit.left;
        vpTop = fit.top;
        vpW = std::max(1, fit.width());
        vpH = std::max(1, fit.height());
        return;
    }
    vpLeft = 0;
    vpTop = 0;
    vpW = std::max(1, fbWidth);
    vpH = std::max(1, fbHeight);
}

void ImageViewController::clampPan(const int vpW, const int vpH) {
    const int effW = win_.effectiveImageWidth();
    const int effH = win_.effectiveImageHeight();
    if (effW <= 0 || effH <= 0 || vpW <= 0 || vpH <= 0 || win_.zoomLevel <= 1.001) {
        win_.panPxX = 0.0;
        win_.panPxY = 0.0;
        return;
    }
    const double fitScale = std::min(
            static_cast<double>(vpW) / static_cast<double>(effW),
            static_cast<double>(vpH) / static_cast<double>(effH));
    const double scaledW = static_cast<double>(effW) * fitScale * win_.zoomLevel;
    const double scaledH = static_cast<double>(effH) * fitScale * win_.zoomLevel;
    const double maxPanX = std::max(0.0, (scaledW - static_cast<double>(vpW)) * 0.5);
    const double maxPanY = std::max(0.0, (scaledH - static_cast<double>(vpH)) * 0.5);
    win_.panPxX = std::clamp(win_.panPxX, -maxPanX, maxPanX);
    win_.panPxY = std::clamp(win_.panPxY, -maxPanY, maxPanY);
}

void ImageViewController::applyQuadTransform(const int vpW, const int vpH) {
    if (!win_.quadInScene || win_.imageWidth <= 0 || win_.imageHeight <= 0 || vpW <= 0 || vpH <= 0) return;
    const int effW = win_.effectiveImageWidth();
    const int effH = win_.effectiveImageHeight();
    const double fitScale = std::min(
            static_cast<double>(vpW) / static_cast<double>(effW),
            static_cast<double>(vpH) / static_cast<double>(effH));
    const float halfW = static_cast<float>(0.5 * static_cast<double>(win_.imageWidth) * fitScale);
    const float halfH = static_cast<float>(0.5 * static_cast<double>(win_.imageHeight) * fitScale);

    clampPan(vpW, vpH);

    constexpr float HALF_PI = 1.5707963267948966f;
    const float rotAngle = -static_cast<float>(win_.viewRotationQuad) * HALF_PI;
    const float flipX = win_.viewFlipH ? -1.0f : 1.0f;
    const float flipY = win_.viewFlipV ? -1.0f : 1.0f;
    const float z = static_cast<float>(win_.zoomLevel);

    const mat4f toNdc = mat4f::scaling(float3{2.0f / static_cast<float>(vpW), 2.0f / static_cast<float>(vpH), 1.0f});
    const mat4f panM = mat4f::translation(float3{static_cast<float>(win_.panPxX), static_cast<float>(-win_.panPxY), 0.0f});
    const mat4f zoomM = mat4f::scaling(float3{z, z, 1.0f});
    const mat4f rotM = mat4f::rotation(rotAngle, float3{0.0f, 0.0f, 1.0f});
    const mat4f flipM = mat4f::scaling(float3{flipX, flipY, 1.0f});
    const mat4f sizeM = mat4f::scaling(float3{halfW, halfH, 1.0f});

    auto& transforms = win_.surface.engine->getTransformManager();
    const auto instance = transforms.getInstance(win_.quadEntity);
    transforms.setTransform(instance, toNdc * panM * zoomM * rotM * flipM * sizeM);
}

void ImageViewController::zoomAt(const double factor, const double clientX, const double clientY) {
    if (win_.thumbnailMode || win_.showingEmptyMessage || !win_.hasLoadedImage || win_.activeWindow() == nullptr) return;
    const int fbW = win_.active().viewportWidth;
    const int fbH = win_.active().viewportHeight;
    if (fbW <= 0 || fbH <= 0 || factor <= 0.0 || std::abs(factor - 1.0) < 1e-4) return;

    // In floating borderless Image View (neither Fullscreen nor Black Background),
    // mouse-wheel scaling grows/shrinks each window axis independently up to the monitor work area
    // (so vertical images keep widening past screen height and panoramas keep growing taller past
    // screen width, with zero empty borders and zero Windows/DWM off-screen swapchain clipping).
    // Once an axis reaches the monitor bound, the full-resolution image continues scaling smoothly
    // inside the window anchored under the cursor and pans cleanly along any overflowed axis.
    if (!win_.useMonitorBackdropWindow() && win_.shown) {
        const int effW = win_.effectiveImageWidth();
        const int effH = win_.effectiveImageHeight();
        if (effW > 0 && effH > 0) {
            const WindowRect cur = win_.currentWindowRect();
            const platform::Rect work = platform::monitorWorkAreaAtPoint(
                    cur.x + cur.width / 2, cur.y + cur.height / 2);
            const int monW = std::max(MIN_WINDOW_SIZE, work.width > 0 ? work.width : 1920);
            const int monH = std::max(MIN_WINDOW_SIZE, work.height > 0 ? work.height : 1080);

            const double fitInMonScale = std::min(
                    static_cast<double>(monW) / static_cast<double>(effW),
                    static_cast<double>(monH) / static_cast<double>(effH));
            const double minScale = std::min(
                    fitInMonScale,
                    std::max(static_cast<double>(MIN_WINDOW_SIZE) / static_cast<double>(effW),
                             static_cast<double>(MIN_WINDOW_SIZE) / static_cast<double>(effH)));
            const double maxDispScale = fitInMonScale * 16.0;

            const double curFitScale = std::min(
                    static_cast<double>(std::max(1, cur.width)) / static_cast<double>(effW),
                    static_cast<double>(std::max(1, cur.height)) / static_cast<double>(effH));
            const double curDispScale = curFitScale * win_.zoomLevel;

            const double newDispScale = std::clamp(curDispScale * factor, minScale, maxDispScale);
            if (std::abs(newDispScale - curDispScale) < 1e-6) return;

            // Image pixel coordinate (relative to image center) currently under the cursor.
            const double imgRelX = (clientX - static_cast<double>(cur.width) * 0.5 - win_.panPxX) / curDispScale;
            const double imgRelY = (clientY - static_cast<double>(cur.height) * 0.5 - win_.panPxY) / curDispScale;

            const int newW = std::clamp(
                    static_cast<int>(std::lround(static_cast<double>(effW) * newDispScale)),
                    MIN_WINDOW_SIZE, monW);
            const int newH = std::clamp(
                    static_cast<int>(std::lround(static_cast<double>(effH) * newDispScale)),
                    MIN_WINDOW_SIZE, monH);

            const double newFitScale = std::min(
                    static_cast<double>(newW) / static_cast<double>(effW),
                    static_cast<double>(newH) / static_cast<double>(effH));
            double newZoom = newDispScale / std::max(1e-9, newFitScale);
            if (newZoom <= 1.005) {
                newZoom = 1.0;
            }

            const double screenCursorX = static_cast<double>(cur.x) + clientX;
            const double screenCursorY = static_cast<double>(cur.y) + clientY;
            const double desiredWinCenterX = screenCursorX - imgRelX * newDispScale;
            const double desiredWinCenterY = screenCursorY - imgRelY * newDispScale;
            // Keep position anchored under the cursor without clamping to the monitor work area.
            // If an axis is already saturated at monitor size, hold its window edge steady and let pan anchor it.
            const int newX = (newW == cur.width && newW >= monW)
                    ? cur.x
                    : static_cast<int>(std::lround(desiredWinCenterX - static_cast<double>(newW) * 0.5));
            const int newY = (newH == cur.height && newH >= monH)
                    ? cur.y
                    : static_cast<int>(std::lround(desiredWinCenterY - static_cast<double>(newH) * 0.5));

            win_.zoomLevel = newZoom;
            if (win_.zoomLevel <= 1.001) {
                win_.panPxX = 0.0;
                win_.panPxY = 0.0;
                win_.panningImage = false;
            } else {
                win_.panPxX = (screenCursorX - static_cast<double>(newX) - static_cast<double>(newW) * 0.5)
                        - imgRelX * newDispScale;
                win_.panPxY = (screenCursorY - static_cast<double>(newY) - static_cast<double>(newH) * 0.5)
                        - imgRelY * newDispScale;
                clampPan(newW, newH);
            }

            if (newW != cur.width || newH != cur.height || newX != cur.x || newY != cur.y) {
                win_.renderer.swapToStandby({newX, newY, newW, newH}, std::nullopt);
            } else {
                win_.renderer.updateSlotLayout(win_.active(), fbW, fbH);
                win_.needsRender = true;
            }
            return;
        }
    }

    int vpLeft = 0, vpTop = 0, vpW = fbW, vpH = fbH;
    activeViewportSize(fbW, fbH, vpLeft, vpTop, vpW, vpH);

    const double minZoom = (win_.useMonitorBackdropWindow() && win_.blackBackground) ? 0.25 : 1.0;
    const double oldZoom = win_.zoomLevel;
    double newZoom = std::clamp(oldZoom * factor, minZoom, 16.0);
    if (std::abs(newZoom - 1.0) < 0.04 && ((oldZoom < 1.0 && factor > 1.0) || (oldZoom > 1.0 && factor < 1.0))) {
        newZoom = 1.0;
    }
    if (std::abs(newZoom - oldZoom) < 1e-4) return;

    const double cursorRelX = (clientX - static_cast<double>(vpLeft)) - static_cast<double>(vpW) * 0.5;
    const double cursorRelY = (clientY - static_cast<double>(vpTop)) - static_cast<double>(vpH) * 0.5;
    const double ratio = newZoom / oldZoom;
    win_.panPxX = cursorRelX - (cursorRelX - win_.panPxX) * ratio;
    win_.panPxY = cursorRelY - (cursorRelY - win_.panPxY) * ratio;
    win_.zoomLevel = newZoom;
    if (win_.zoomLevel <= 1.001) {
        win_.panPxX = 0.0;
        win_.panPxY = 0.0;
        win_.panningImage = false;
    }
    win_.renderer.updateSlotLayout(win_.active(), fbW, fbH);
    win_.needsRender = true;
}

void ImageViewController::resetZoom() {
    if (win_.thumbnailMode || win_.showingEmptyMessage || !win_.hasLoadedImage) return;
    win_.zoomLevel = 1.0;
    win_.panPxX = 0.0;
    win_.panPxY = 0.0;
    win_.panningImage = false;
    if (!win_.useMonitorBackdropWindow() && win_.shown && win_.activeWindow() != nullptr) {
        const MonitorBounds monitor = monitorForWindow(win_.activeWindow());
        const ViewSizeMode nonFsMode = (win_.viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect rect = windowRectForImage(win_.effectiveImageWidth(), win_.effectiveImageHeight(), monitor, nonFsMode);
        const WindowRect cur = win_.currentWindowRect();
        if (cur.width != rect.width || cur.height != rect.height) {
            win_.renderer.swapToStandby(rect, std::nullopt);
            return;
        }
    }
    win_.renderer.updateSlotLayout(win_.active(), win_.active().viewportWidth, win_.active().viewportHeight);
    win_.needsRender = true;
}

void ImageViewController::applyTransformChange(const bool dimsChanged) {
    if (win_.thumbnailMode || win_.showingEmptyMessage || !win_.hasLoadedImage || win_.activeWindow() == nullptr) return;
    if (dimsChanged) {
        win_.zoomLevel = 1.0;
        win_.panPxX = 0.0;
        win_.panPxY = 0.0;
        win_.panningImage = false;
    }
    if (dimsChanged && win_.shown && !win_.useMonitorBackdropWindow()) {
        const MonitorBounds monitor = monitorForWindow(win_.activeWindow());
        const ViewSizeMode nonFsMode = (win_.viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect rect = windowRectForImage(win_.effectiveImageWidth(), win_.effectiveImageHeight(), monitor, nonFsMode);
        win_.renderer.swapToStandby(rect, std::nullopt);
    } else if (dimsChanged && win_.shown && win_.useMonitorBackdropWindow() && !win_.blackBackground) {
        const WindowRect monRect{
                win_.fullscreenMonitor.x, win_.fullscreenMonitor.y,
                win_.fullscreenMonitor.width, win_.fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
        win_.renderer.swapToStandby(monRect, fittedRectInMonitor());
    } else {
        win_.renderer.updateSlotLayout(win_.active(), win_.active().viewportWidth, win_.active().viewportHeight);
        win_.needsRender = true;
    }
}

void ImageViewController::rotate(const int deltaQuad) {
    if (win_.thumbnailMode || win_.showingEmptyMessage || !win_.hasLoadedImage) return;
    win_.viewRotationQuad = (win_.viewRotationQuad + deltaQuad % 4 + 4) % 4;
    applyTransformChange((deltaQuad % 2) != 0);
}

void ImageViewController::flip(const bool horizontal) {
    if (win_.thumbnailMode || win_.showingEmptyMessage || !win_.hasLoadedImage) return;
    if (horizontal) {
        win_.viewFlipH = !win_.viewFlipH;
        applyTransformChange(false);
    } else {
        win_.viewFlipV = !win_.viewFlipV;
        applyTransformChange(false);
    }
}

void ImageViewController::toggleHudPinned() {
    const bool savedHud = win_.overlays.hud.togglePinned();
    win_.nav.updateFolderSettings([savedHud](AppSettings& s) { s.hudPinned = savedHud; });
    win_.uiDirty = true;
    win_.needsRender = true;
}

void ImageViewController::updateHudOverlay() {
    std::string text;
    float opacity = 0.0f;
    if (win_.overlays.hud.isPinned()) {
        text = win_.buildPinnedHudText();
        opacity = 1.0f;
    } else if (win_.isSelectedThumbRendering()) {
        text = "Rendering thumbnail...";
        opacity = 0.92f;
    }
    if (win_.overlays.hud.setContent(std::move(text), opacity)) {
        win_.uiDirty = true;
    }
}

void ImageViewController::toggleBlackBackground() {
    if (win_.thumbnailMode || win_.showingEmptyMessage || win_.activeWindow() == nullptr) return;
    if (!win_.blackBackground && !win_.fullscreen) {
        win_.fullscreenMonitor = monitorForWindow(win_.activeWindow());
    }
    win_.blackBackground = !win_.blackBackground;
    win_.renderer.applyBackgroundClearColors();

    const MonitorBounds monitor = win_.fullscreen ? win_.fullscreenMonitor : monitorForWindow(win_.activeWindow());
    if (win_.blackBackground) {
        const WindowRect monRect{
                monitor.x, monitor.y,
                monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
        win_.renderer.swapToStandby(monRect, std::nullopt);
    } else if (win_.fullscreen) {
        const WindowRect monRect{
                win_.fullscreenMonitor.x, win_.fullscreenMonitor.y,
                win_.fullscreenMonitor.width, win_.fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
        win_.renderer.swapToStandby(monRect, fittedRectInMonitor());
    } else {
        const int contentW = (win_.hasLoadedImage && win_.effectiveImageWidth() > 0) ? win_.effectiveImageWidth() : DEFAULT_WINDOW_WIDTH;
        const int contentH = (win_.hasLoadedImage && win_.effectiveImageHeight() > 0) ? win_.effectiveImageHeight() : DEFAULT_WINDOW_HEIGHT;
        const WindowRect rect = windowRectForImage(contentW, contentH, monitor, win_.viewSizeMode);
        win_.renderer.swapToStandby(rect, std::nullopt);
    }
    const bool savedBlackBg = win_.blackBackground;
    win_.nav.updateFolderSettings([savedBlackBg](AppSettings& s) { s.blackBackground = savedBlackBg; });
    log(std::string("Black background: ") + (win_.blackBackground ? "ON" : "OFF"));
}

PixelRect ImageViewController::fittedRectInMonitor() const {
    const int monW = std::max(1, win_.fullscreenMonitor.width);
    const int monH = std::max(1, win_.fullscreenMonitor.height);
    const int effW = win_.effectiveImageWidth();
    const int effH = win_.effectiveImageHeight();
    if (!win_.hasLoadedImage || effW <= 0 || effH <= 0) {
        return {0, 0, monW, monH};
    }
    int fitW = effW;
    int fitH = effH;
    if (win_.viewSizeMode == ViewSizeMode::Fullscreen) {
        const double scale = std::min(
                static_cast<double>(monW) / static_cast<double>(effW),
                static_cast<double>(monH) / static_cast<double>(effH));
        fitW = std::clamp(static_cast<int>(std::lround(effW * scale)), 1, monW);
        fitH = std::clamp(static_cast<int>(std::lround(effH * scale)), 1, monH);
    } else if (win_.viewSizeMode == ViewSizeMode::Fit80) {
        const double scale = std::min(
                (static_cast<double>(monW) * MAX_FIT_SCREEN_FRACTION) / static_cast<double>(effW),
                (static_cast<double>(monH) * MAX_FIT_SCREEN_FRACTION) / static_cast<double>(effH));
        fitW = std::clamp(static_cast<int>(std::lround(effW * scale)), 1, monW);
        fitH = std::clamp(static_cast<int>(std::lround(effH * scale)), 1, monH);
    } else {
        if (effW > monW || effH > monH) {
            const double scale = std::min(
                    static_cast<double>(monW) / static_cast<double>(effW),
                    static_cast<double>(monH) / static_cast<double>(effH));
            fitW = std::clamp(static_cast<int>(std::lround(effW * scale)), 1, monW);
            fitH = std::clamp(static_cast<int>(std::lround(effH * scale)), 1, monH);
        } else {
            fitW = std::clamp(effW, 1, monW);
            fitH = std::clamp(effH, 1, monH);
        }
    }
    const int left = (monW - fitW) / 2;
    const int top = (monH - fitH) / 2;
    return {left, top, left + fitW, top + fitH};
}

void ImageViewController::uploadDecodedImage(LoadedImage& decoded, const std::string& label, const bool resizeWindow) {
    const bool isAnim = decoded.animation.has_value() && decoded.animation->isAnimated();
    const uint32_t levels = isAnim ? 1u : mipLevelsFor(decoded.width, decoded.height);
    filament::Texture* newTexture = filament::Texture::Builder()
            .width(static_cast<uint32_t>(decoded.width))
            .height(static_cast<uint32_t>(decoded.height))
            .levels(levels)
            .sampler(filament::Texture::Sampler::SAMPLER_2D)
            .format(filament::Texture::InternalFormat::SRGB8_A8)
            .usage(isAnim
                    ? filament::Texture::Usage::DEFAULT
                    : (filament::Texture::Usage::DEFAULT | filament::Texture::Usage::GEN_MIPMAPPABLE))
            .build(*win_.surface.engine);

    const size_t byteSize = static_cast<size_t>(decoded.width) * static_cast<size_t>(decoded.height) * 4u;
    auto* pixelOwner = new LoadedImage();
    pixelOwner->pixels = decoded.pixels;
    pixelOwner->allocator = decoded.allocator;
    decoded.pixels = nullptr;  // Ownership transferred to Filament.
    filament::Texture::PixelBufferDescriptor buffer(
            pixelOwner->pixels,
            byteSize,
            filament::Texture::Format::RGBA,
            filament::Texture::Type::UBYTE,
            [](void*, size_t, void* user) {
                delete static_cast<LoadedImage*>(user);
            },
            pixelOwner);

    newTexture->setImage(*win_.surface.engine, 0, std::move(buffer));
    if (levels > 1) {
        newTexture->generateMipmaps(*win_.surface.engine);
    }
    if (win_.shown) {
        win_.surface.engine->flushAndWait();
    }

    filament::TextureSampler sampler(
            levels > 1 ? filament::TextureSampler::MinFilter::LINEAR_MIPMAP_LINEAR
                       : filament::TextureSampler::MinFilter::LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
    win_.materialInstance->setParameter("picture", newTexture, sampler);

    filament::Texture* previousTexture = win_.imageTexture;
    win_.imageTexture = newTexture;
    win_.imageWidth = decoded.width;
    win_.imageHeight = decoded.height;
    win_.hasLoadedImage = true;
    resetTransform();
    win_.animPlayer.setAnimation(std::move(decoded.animation));
    win_.renderer.setSceneMode(false);

    bool flushed = false;
    win_.renderer.applyBackgroundClearColors();
    if (!win_.shown) {
        win_.renderer.updateSlotLayout(win_.active());
        win_.needsRender = true;
    } else if (win_.useMonitorBackdropWindow()) {
        const WindowRect monRect{
                win_.fullscreenMonitor.x, win_.fullscreenMonitor.y,
                win_.fullscreenMonitor.width, win_.fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
        const std::optional<PixelRect> targetClip = win_.blackBackground
                ? std::nullopt
                : std::optional<PixelRect>(fittedRectInMonitor());
        const bool clipMatches = targetClip.has_value()
                ? (win_.windowHost.clipRegion(win_.surface.activeSlot) == *targetClip)
                : !win_.windowHost.hasClipRegion(win_.surface.activeSlot);
        if (clipMatches && win_.windowHost.matchesWindowRect(win_.surface.activeSlot, monRect)) {
            win_.renderer.updateSlotLayout(win_.active(), monRect.width, monRect.height);
            win_.windowHost.waitVBlank();
            flushed = win_.renderer.renderSlot(win_.active(), true, false);
        } else {
            flushed = win_.renderer.swapToStandby(monRect, targetClip);
        }
    } else if (resizeWindow) {
        const MonitorBounds monitor = monitorForWindow(win_.activeWindow());
        const ViewSizeMode nonFsMode = (win_.viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect targetRect = windowRectForImage(win_.imageWidth, win_.imageHeight, monitor, nonFsMode);
        if (win_.windowHost.matchesWindowRect(win_.surface.activeSlot, targetRect) && !win_.windowHost.hasClipRegion(win_.surface.activeSlot)) {
            win_.renderer.updateSlotLayout(win_.active(), targetRect.width, targetRect.height);
            win_.windowHost.waitVBlank();
            flushed = win_.renderer.renderSlot(win_.active(), true, false);
        } else {
            flushed = win_.renderer.swapToStandby(targetRect, std::nullopt);
        }
    } else {
        win_.renderer.updateSlotLayout(win_.active());
        win_.windowHost.waitVBlank();
        flushed = win_.renderer.renderSlot(win_.active(), true, false);
    }

    if (previousTexture != nullptr) {
        if (!flushed) {
            win_.surface.engine->flushAndWait();
        }
        win_.surface.engine->destroy(previousTexture);
    }

    std::string loadMsg = "Loaded image: " + label + " (" + std::to_string(win_.imageWidth) + "x" + std::to_string(win_.imageHeight);
    if (win_.animPlayer.isAnimated()) {
        loadMsg += ", animated " + std::to_string(win_.animPlayer.frameCount()) + " frames";
    }
    loadMsg += ")";
    log(loadMsg);
}

bool ImageViewController::loadImage(const std::filesystem::path& filePath, const bool resizeWindow, const bool updateFolderIndex) {
    if (win_.thumbnailMode) {
        win_.thumbCache.clearPending();
        if (win_.runtime != nullptr) {
            win_.runtime->mediaArt.cancelWindow(win_.windowId);
        }
    }
    const file_utils::FileStamp loadedStamp = file_utils::readFileStamp(filePath);
    LoadedImage decoded;
    if (std::optional<LoadedImage> prefetched = win_.prefetcher.take(filePath)) {
        decoded = std::move(*prefetched);
    } else {
        decoded = decodeImageFile(filePath, /*decodeAnimation=*/true);
    }
    if (decoded.pixels == nullptr) {
        logError("Failed to decode image: " + utf8FromPath(filePath) + " (" + decoded.error + ")");
        return false;
    }
    win_.currentFilePath = resolveFullPathKeepLink(filePath);  // Delete and rename act on this path.
    win_.currentFileStamp = loadedStamp;
    if (updateFolderIndex) {
        const std::filesystem::path nextDir = win_.currentFilePath.parent_path();
        if (!nextDir.empty() && !pathsEqual(win_.folderIndex.directory(), nextDir)) {
            win_.nav.applyFolderSettings(nextDir);
            win_.renderer.applyBackgroundClearColors();
        }
    }
    win_.showingEmptyMessage = false;
    win_.thumbnailMode = false;
    uploadDecodedImage(decoded, utf8FromPath(filePath), resizeWindow);
    win_.updateWindowTitle(win_.currentFilePath);
    if (updateFolderIndex) {
        win_.folderIndex.setCurrentFile(win_.currentFilePath);
        win_.folderWatcher.watch(win_.currentFilePath.parent_path());
    }
    win_.prefetcher.requestNeighbors();
    return true;
}

void ImageViewController::navigateFavorite(const int delta) {
    if (delta == 0 || win_.showingEmptyMessage) return;
    win_.favorites.reloadIfChanged();
    if (win_.favorites.empty()) return;

    if (win_.thumbnailMode) {
        if (win_.thumbFiles.size() <= win_.thumbDirCount) return;
        const size_t imgCount = win_.thumbFiles.size() - win_.thumbDirCount;
        const int direction = delta > 0 ? 1 : -1;
        const int steps = std::abs(delta);
        size_t cur = (win_.thumbSelected >= win_.thumbDirCount)
                ? (win_.thumbSelected - win_.thumbDirCount)
                : (direction > 0 ? imgCount - 1 : 0);

        size_t targetImgIdx = cur;
        bool foundAny = false;
        for (int s = 0; s < steps; s++) {
            bool stepFound = false;
            for (size_t offset = 1; offset <= imgCount; offset++) {
                const auto idx = static_cast<size_t>(
                        (static_cast<std::ptrdiff_t>(cur) + direction * static_cast<std::ptrdiff_t>(offset) +
                         static_cast<std::ptrdiff_t>(imgCount)) % static_cast<std::ptrdiff_t>(imgCount));
                if (win_.favorites.contains(win_.thumbFiles[win_.thumbDirCount + idx])) {
                    cur = idx;
                    targetImgIdx = idx;
                    stepFound = true;
                    foundAny = true;
                    break;
                }
            }
            if (!stepFound) return;
        }
        if (foundAny) {
            win_.thumbGrid.selectIndex(win_.thumbDirCount + targetImgIdx, true);
        }
        return;
    }

    const std::vector<std::filesystem::path> files = win_.folderIndex.allFiles();
    if (files.empty()) return;

    const size_t total = files.size();
    const int direction = delta > 0 ? 1 : -1;
    const int steps = std::abs(delta);
    size_t cur = std::min(win_.folderIndex.currentIndex(), total - 1);

    size_t targetIdx = cur;
    bool foundAny = false;
    for (int s = 0; s < steps; s++) {
        bool stepFound = false;
        for (size_t offset = 1; offset <= total; offset++) {
            const auto idx = static_cast<size_t>(
                    (static_cast<std::ptrdiff_t>(cur) + direction * static_cast<std::ptrdiff_t>(offset) +
                     static_cast<std::ptrdiff_t>(total)) % static_cast<std::ptrdiff_t>(total));
            if (win_.favorites.contains(files[idx])) {
                cur = idx;
                targetIdx = idx;
                stepFound = true;
                foundAny = true;
                break;
            }
        }
        if (!stepFound) return;
    }

    if (!foundAny) return;

    if (win_.hasLoadedImage && !win_.currentFilePath.empty() && pathsEqual(files[targetIdx], win_.currentFilePath)) {
        return;
    }
    // Try targetIdx first, and if it fails to decode, continue scanning favorites in direction.
    for (size_t offset = 0; offset < total; offset++) {
        const auto idx = static_cast<size_t>(
                (static_cast<std::ptrdiff_t>(targetIdx) + direction * static_cast<std::ptrdiff_t>(offset) +
                 static_cast<std::ptrdiff_t>(total)) % static_cast<std::ptrdiff_t>(total));
        if (!win_.favorites.contains(files[idx])) continue;
        if (win_.hasLoadedImage && !win_.currentFilePath.empty() && pathsEqual(files[idx], win_.currentFilePath)) {
            return;
        }
        if (const std::optional<std::filesystem::path> chosen = win_.folderIndex.selectIndex(idx);
            chosen.has_value() && loadImage(*chosen, !win_.fullscreen, false)) {
            return;
        }
    }
}

void ImageViewController::navigateFolder(const int delta) {
    if (delta == 0) return;
    if (!win_.folderIndex.isReady()) {
        win_.modals.showToast("Indexing Folder", "Please wait while files are scanned.", ModalTone::Warning);
        return;
    }
    const size_t total = win_.folderIndex.imageCount();
    if (total <= 1) return;

    const int direction = delta > 0 ? 1 : -1;
    int stepDelta = delta;
    for (size_t attempt = 0; attempt < total; attempt++) {
        const std::optional<std::filesystem::path> nextPath = win_.folderIndex.step(stepDelta);
        if (!nextPath.has_value()) return;
        if (loadImage(*nextPath, !win_.fullscreen, false)) return;
        stepDelta = direction;
    }
}

namespace {

std::vector<uint8_t> renderEmptyFolderCardRgba(const int width, const int height) {
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 255);
    for (int y = 0; y < height; y++) {
        const bool isBorderY = (y == 0 || y == height - 1);
        for (int x = 0; x < width; x++) {
            const bool isBorder = isBorderY || x == 0 || x == width - 1;
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
            rgba[o + 0] = isBorder ? 52 : 20;
            rgba[o + 1] = isBorder ? 54 : 20;
            rgba[o + 2] = isBorder ? 60 : 22;
            rgba[o + 3] = 255;
        }
    }
    platform::drawCenteredTextOnRgba(
            rgba.data(), width, height,
            24, height / 2 - 36, width - 24, height / 2 + 2,
            "No images in this folder", 26, true, 236, 239, 244, false);
    platform::drawCenteredTextOnRgba(
            rgba.data(), width, height,
            24, height / 2 + 8, width - 24, height / 2 + 40,
            "Drop an image or folder, press Backspace to go up, or Q to close",
            15, false, 152, 158, 168, false);
    return rgba;
}

}  // namespace

void ImageViewController::showEmptyFolderMessage() {
    win_.thumbCache.clearPending();
    constexpr int CARD_W = 560;
    constexpr int CARD_H = 220;

    std::vector<uint8_t> rgba = renderEmptyFolderCardRgba(CARD_W, CARD_H);
    filament::Texture* newTexture = filament::Texture::Builder()
            .width(static_cast<uint32_t>(CARD_W))
            .height(static_cast<uint32_t>(CARD_H))
            .levels(1)
            .sampler(filament::Texture::Sampler::SAMPLER_2D)
            .format(filament::Texture::InternalFormat::SRGB8_A8)
            .build(*win_.surface.engine);

    newTexture->setImage(*win_.surface.engine, 0,
            pixelBufferFromVector(std::move(rgba),
                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    if (win_.shown) {
        win_.surface.engine->flushAndWait();
    }

    filament::TextureSampler sampler(
            filament::TextureSampler::MinFilter::LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
    win_.materialInstance->setParameter("picture", newTexture, sampler);

    filament::Texture* previousTexture = win_.imageTexture;
    win_.imageTexture = newTexture;
    win_.imageWidth = CARD_W;
    win_.imageHeight = CARD_H;
    win_.hasLoadedImage = false;
    win_.showingEmptyMessage = true;
    win_.thumbnailMode = false;
    win_.fullscreen = false;
    win_.slideshow.stop();
    win_.animPlayer.clear();
    win_.currentFilePath.clear();
    win_.thumbFiles.clear();
    win_.thumbFilenamesUtf8.clear();
    win_.thumbSelected = 0;
    win_.thumbSelection.clear();

    win_.renderer.setSceneMode(false);
    win_.starDirty = true;
    win_.renderer.applyBackgroundClearColors();

    const MonitorBounds monitor = monitorForWindow(win_.activeWindow());
    const WindowRect targetRect = centeredWindowRect(CARD_W, CARD_H, monitor);
    bool flushed = false;
    if (win_.shown) {
        if (win_.windowHost.matchesWindowRect(win_.surface.activeSlot, targetRect) && !win_.windowHost.hasClipRegion(win_.surface.activeSlot)) {
            win_.renderer.updateSlotLayout(win_.active(), targetRect.width, targetRect.height);
            win_.windowHost.waitVBlank();
            flushed = win_.renderer.renderSlot(win_.active(), true, false);
        } else {
            flushed = win_.renderer.swapToStandby(targetRect, std::nullopt);
        }
    }

    if (previousTexture != nullptr) {
        if (!flushed) {
            win_.surface.engine->flushAndWait();
        }
        win_.surface.engine->destroy(previousTexture);
    }

    const std::filesystem::path dir = win_.folderIndex.directory();
    std::string title = "epsydo - No images";
    if (!dir.empty() && !dir.filename().empty()) {
        title = utf8FromPath(dir.filename()) + " (empty)";
    }
    win_.currentTitle = std::move(title);
    win_.windowHost.setTitle(win_.currentTitle);
    win_.windowHost.setWindowIconForPath(dir, /*isDirectory=*/true);
    if (win_.windowHost.isMetadataWindowOpen()) {
        win_.refreshMetadataWindow();
    }
}

bool ImageViewController::loadNextNonPendingImage(const std::unordered_set<std::string>& pendingKeys) {
    const std::vector<std::filesystem::path> files = win_.folderIndex.allFiles();
    if (files.empty()) return false;
    const size_t total = files.size();
    const size_t startIdx = std::min(win_.folderIndex.currentIndex(), total - 1);
    for (size_t offset = 0; offset < total; offset++) {
        const size_t idx = (startIdx + offset) % total;
        const std::string key = FavoritesStore::normalizeKey(files[idx]);
        if (pendingKeys.find(key) != pendingKeys.end()) continue;
        const std::optional<std::filesystem::path> chosen = win_.folderIndex.selectIndex(idx);
        if (chosen.has_value() && loadImage(*chosen, !win_.fullscreen, false)) {
            return true;
        }
    }
    return false;
}

void ImageViewController::setViewSizeMode(const ViewSizeMode targetMode) {
    if (win_.showingEmptyMessage || win_.activeWindow() == nullptr) return;
    if (win_.thumbnailMode) {
        // Image size/fullscreen shortcuts in Explorer only apply when a supported image is selected;
        // never trigger generic shell file execution (e.g. launching an .exe or script).
        if (win_.thumbSelection.empty() || win_.thumbSelected >= win_.thumbFiles.size() || win_.isThumbDirectory(win_.thumbSelected)) {
            return;
        }
        if (!FolderIndex::isSupportedImageExtension(win_.thumbFiles[win_.thumbSelected])) {
            return;
        }
        win_.nav.exitThumbnailModeAndOpenSelected(false, targetMode, false);
        return;
    }
    if (win_.viewSizeMode == targetMode && win_.fullscreen == (targetMode == ViewSizeMode::Fullscreen)) {
        return;
    }

    const MonitorBounds monitor = (win_.fullscreen || win_.blackBackground)
            ? win_.fullscreenMonitor
            : monitorForWindow(win_.activeWindow());
    win_.viewSizeMode = targetMode;
    win_.fullscreen = (targetMode == ViewSizeMode::Fullscreen);
    if (win_.fullscreen || win_.blackBackground) {
        win_.fullscreenMonitor = monitor;
        const WindowRect monRect{
                win_.fullscreenMonitor.x, win_.fullscreenMonitor.y,
                win_.fullscreenMonitor.width, win_.fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
        const std::optional<PixelRect> targetClip = win_.blackBackground
                ? std::nullopt
                : std::optional<PixelRect>(fittedRectInMonitor());
        const bool clipMatches = targetClip.has_value()
                ? (win_.windowHost.clipRegion(win_.surface.activeSlot) == *targetClip)
                : !win_.windowHost.hasClipRegion(win_.surface.activeSlot);
        if (clipMatches && win_.windowHost.matchesWindowRect(win_.surface.activeSlot, monRect)) {
            win_.renderer.updateSlotLayout(win_.active(), monRect.width, monRect.height);
            win_.windowHost.waitVBlank();
            win_.renderer.renderSlot(win_.active(), true, false);
        } else {
            win_.renderer.swapToStandby(monRect, targetClip);
        }
    } else {
        const int contentW = (win_.hasLoadedImage && win_.effectiveImageWidth() > 0) ? win_.effectiveImageWidth() : DEFAULT_WINDOW_WIDTH;
        const int contentH = (win_.hasLoadedImage && win_.effectiveImageHeight() > 0) ? win_.effectiveImageHeight() : DEFAULT_WINDOW_HEIGHT;
        const WindowRect rect = windowRectForImage(contentW, contentH, monitor, targetMode);
        win_.renderer.swapToStandby(rect, std::nullopt);
    }
    const int savedMode = (win_.viewSizeMode == ViewSizeMode::Fullscreen) ? 1
            : (win_.viewSizeMode == ViewSizeMode::Actual ? 2 : 0);
    win_.nav.updateFolderSettings([savedMode](AppSettings& s) { s.viewSizeMode = savedMode; });
    const char* modeName = targetMode == ViewSizeMode::Fullscreen ? "Fullscreen"
            : (targetMode == ViewSizeMode::Actual ? "Actual Size" : "Fit 80%");
    log(std::string("View size mode: ") + modeName);
}

void ImageViewController::cycleViewSizeMode() {
    if (win_.showingEmptyMessage || win_.activeWindow() == nullptr) return;
    if (win_.thumbnailMode) {
        setViewSizeMode(ViewSizeMode::Fullscreen);
        return;
    }
    switch (win_.viewSizeMode) {
        case ViewSizeMode::Fit80:
            setViewSizeMode(ViewSizeMode::Fullscreen);
            break;
        case ViewSizeMode::Fullscreen:
            setViewSizeMode(ViewSizeMode::Actual);
            break;
        case ViewSizeMode::Actual:
            setViewSizeMode(ViewSizeMode::Fit80);
            break;
    }
}

