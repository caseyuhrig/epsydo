#include "explorer_window.h"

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

std::filesystem::path ExplorerWindow::activeContextFilePath() const {
    if (showingEmptyMessage) return {};
    if (thumbnailMode) {
        const std::optional<size_t> idx = activeThumbIndex();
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

void ExplorerWindow::updateWindowTitle(const std::filesystem::path& filePath) {
    std::string title = "epsydo";
    if (thumbnailMode) {
        const std::filesystem::path folder = activeFolderPath();
        const std::filesystem::path& titleTarget = !folder.empty() ? folder : filePath;
        if (!titleTarget.empty()) {
            const std::string name = folderDisplayName(titleTarget);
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

void ExplorerWindow::resetImageTransform() {
    zoomLevel = 1.0;
    panPxX = 0.0;
    panPxY = 0.0;
    panningImage = false;
    viewRotationQuad = 0;
    viewFlipH = false;
    viewFlipV = false;
}

bool ExplorerWindow::selectFolderIndexByPath(const std::filesystem::path& path) {
    if (path.empty()) return false;
    const std::vector<std::filesystem::path> files = folderIndex.allFiles();
    for (size_t i = 0; i < files.size(); i++) {
        if (pathsEqual(files[i], path)) {
            folderIndex.selectIndex(i);
            return true;
        }
    }
    return false;
}

void ExplorerWindow::stopSlideshow(const bool /*notify*/) {
    slideshow.stop();
}

void ExplorerWindow::rebuildSlideshowOrder() {
    slideshow.rebuildOrder(folderIndex.allFiles(), currentFilePath);
}

void ExplorerWindow::toggleSlideshow() {
    if (showingEmptyMessage) return;
    if (slideshow.isActive()) {
        stopSlideshow(true);
        return;
    }
    if (thumbnailMode) {
        if (folderIndex.imageCount() <= 1) {
            showToast("Slideshow Unavailable", "Need at least 2 images in this folder.", ModalTone::Warning);
            return;
        }
        if (thumbSelected >= thumbFiles.size() || isThumbDirectory(thumbSelected) ||
            !FolderIndex::isSupportedImageExtension(thumbFiles[thumbSelected])) {
            bool foundImg = false;
            for (size_t i = thumbDirCount; i < thumbFiles.size(); i++) {
                if (FolderIndex::isSupportedImageExtension(thumbFiles[i])) {
                    selectThumbnailIndex(i, false);
                    foundImg = true;
                    break;
                }
            }
            if (!foundImg) {
                const auto allImgs = folderIndex.allFiles();
                if (!allImgs.empty() && shared != nullptr) {
                    PendingOpenImage req;
                    req.sourceId = windowId;
                    req.imagePath = allImgs.front();
                    req.monitor = (activeWindow() != nullptr) ? monitorForWindow(activeWindow()) : fullscreenMonitor;
                    req.sortOrder = folderIndex.sortOrder();
                    req.sortAscending = folderIndex.sortAscending();
                    req.thumbCellSize = thumbLayout.cellSize;
                    req.navPaneWidthDip = navPaneWidthDip;
                    req.chromeVisible = explorerChromeVisible;
                    req.captionsVisible = thumbCaptionsVisible;
                    req.galleryMode = thumbGalleryMode;
                    req.useMoviePosters = useMoviePosters;
                    req.startSlideshow = true;
                    shared->pendingOpenImage = std::move(req);
                }
                return;
            }
        }
        exitThumbnailModeAndOpenSelected(false, std::nullopt, true);
        return;
    }
    if (folderIndex.imageCount() <= 1) {
        showToast("Slideshow Unavailable", "Need at least 2 images in this folder.", ModalTone::Warning);
        return;
    }
    slideshow.start(folderIndex.allFiles(), currentFilePath);
    const int secs = std::max(1, slideshow.intervalMs() / 1000);
    log("Slideshow: ON (" + std::to_string(secs) + "s" + (slideshow.isShuffled() ? ", shuffle" : "") + ")");
}

void ExplorerWindow::setSlideshowInterval(const int ms) {
    slideshow.setIntervalMs(ms);
    const int savedInterval = slideshow.intervalMs();
    updateFolderSettings([savedInterval](AppSettings& s) { s.slideshowIntervalMs = savedInterval; });
    showToast("Slideshow Interval", std::to_string(savedInterval / 1000) + " seconds per image", ModalTone::Info);
}

void ExplorerWindow::toggleSlideshowShuffle() {
    const bool savedShuffle = slideshow.toggleShuffle();
    if (slideshow.isActive()) {
        rebuildSlideshowOrder();
    }
    updateFolderSettings([savedShuffle](AppSettings& s) { s.slideshowShuffle = savedShuffle; });
    showToast("Slideshow Shuffle", savedShuffle ? "Shuffle enabled" : "Shuffle disabled", ModalTone::Info);
}

void ExplorerWindow::advanceSlideshowIfDue() {
    if (!slideshow.isActive() || thumbnailMode || showingEmptyMessage || transferInProgress) return;
    if (!slideshow.consumeDueTick()) return;

    if (slideshow.isShuffled()) {
        const auto allFiles = folderIndex.allFiles();
        const size_t maxAttempts = std::max<size_t>(1, std::max(slideshow.orderSize(), allFiles.size()));
        for (size_t attempt = 0; attempt < maxAttempts; attempt++) {
            const auto nextFile = slideshow.nextShuffledPath(allFiles, currentFilePath);
            if (!nextFile.has_value()) return;
            if (selectFolderIndexByPath(*nextFile) && loadImage(*nextFile, !fullscreen, false)) {
                return;
            }
        }
    } else {
        navigateFolder(1);
    }
}

void ExplorerWindow::advanceAnimationIfDue() {
    if (thumbnailMode || showingEmptyMessage) return;
    if (animPlayer.advanceIfDue(engine, imageTexture)) {
        needsRender = true;
    }
}

void ExplorerWindow::toggleAnimPause() {
    if (thumbnailMode || showingEmptyMessage) return;
    animPlayer.togglePause();
}

void ExplorerWindow::stepAnimationFrame(const int delta) {
    if (delta == 0 || thumbnailMode || showingEmptyMessage) return;
    if (animPlayer.stepFrame(delta, engine, imageTexture)) {
        needsRender = true;
    }
}

void ExplorerWindow::activeImageViewportSize(const int fbWidth, const int fbHeight, int& vpLeft, int& vpTop, int& vpW, int& vpH) const {
    if (useMonitorBackdropWindow()) {
        if (blackBackground && zoomLevel > 1.001) {
            vpLeft = 0;
            vpTop = 0;
            vpW = std::max(1, fullscreenMonitor.width);
            vpH = std::max(1, fullscreenMonitor.height);
            return;
        }
        const PixelRect fit = fittedImageRectInMonitor();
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

void ExplorerWindow::clampPan(const int vpW, const int vpH) {
    const int effW = effectiveImageWidth();
    const int effH = effectiveImageHeight();
    if (effW <= 0 || effH <= 0 || vpW <= 0 || vpH <= 0 || zoomLevel <= 1.001) {
        panPxX = 0.0;
        panPxY = 0.0;
        return;
    }
    const double fitScale = std::min(
            static_cast<double>(vpW) / static_cast<double>(effW),
            static_cast<double>(vpH) / static_cast<double>(effH));
    const double scaledW = static_cast<double>(effW) * fitScale * zoomLevel;
    const double scaledH = static_cast<double>(effH) * fitScale * zoomLevel;
    const double maxPanX = std::max(0.0, (scaledW - static_cast<double>(vpW)) * 0.5);
    const double maxPanY = std::max(0.0, (scaledH - static_cast<double>(vpH)) * 0.5);
    panPxX = std::clamp(panPxX, -maxPanX, maxPanX);
    panPxY = std::clamp(panPxY, -maxPanY, maxPanY);
}

void ExplorerWindow::applyImageQuadTransform(const int vpW, const int vpH) {
    if (!quadInScene || imageWidth <= 0 || imageHeight <= 0 || vpW <= 0 || vpH <= 0) return;
    const int effW = effectiveImageWidth();
    const int effH = effectiveImageHeight();
    const double fitScale = std::min(
            static_cast<double>(vpW) / static_cast<double>(effW),
            static_cast<double>(vpH) / static_cast<double>(effH));
    const float halfW = static_cast<float>(0.5 * static_cast<double>(imageWidth) * fitScale);
    const float halfH = static_cast<float>(0.5 * static_cast<double>(imageHeight) * fitScale);

    clampPan(vpW, vpH);

    constexpr float HALF_PI = 1.5707963267948966f;
    const float rotAngle = -static_cast<float>(viewRotationQuad) * HALF_PI;
    const float flipX = viewFlipH ? -1.0f : 1.0f;
    const float flipY = viewFlipV ? -1.0f : 1.0f;
    const float z = static_cast<float>(zoomLevel);

    const mat4f toNdc = mat4f::scaling(float3{2.0f / static_cast<float>(vpW), 2.0f / static_cast<float>(vpH), 1.0f});
    const mat4f panM = mat4f::translation(float3{static_cast<float>(panPxX), static_cast<float>(-panPxY), 0.0f});
    const mat4f zoomM = mat4f::scaling(float3{z, z, 1.0f});
    const mat4f rotM = mat4f::rotation(rotAngle, float3{0.0f, 0.0f, 1.0f});
    const mat4f flipM = mat4f::scaling(float3{flipX, flipY, 1.0f});
    const mat4f sizeM = mat4f::scaling(float3{halfW, halfH, 1.0f});

    auto& transforms = engine->getTransformManager();
    const auto instance = transforms.getInstance(quadEntity);
    transforms.setTransform(instance, toNdc * panM * zoomM * rotM * flipM * sizeM);
}

void ExplorerWindow::zoomImageAt(const double factor, const double clientX, const double clientY) {
    if (thumbnailMode || showingEmptyMessage || !hasLoadedImage || activeWindow() == nullptr) return;
    const int fbW = active().viewportWidth;
    const int fbH = active().viewportHeight;
    if (fbW <= 0 || fbH <= 0 || factor <= 0.0 || std::abs(factor - 1.0) < 1e-4) return;

    // In floating borderless Image View (neither Fullscreen nor Black Background),
    // mouse-wheel scaling grows/shrinks each window axis independently up to the monitor work area
    // (so vertical images keep widening past screen height and panoramas keep growing taller past
    // screen width, with zero empty borders and zero Windows/DWM off-screen swapchain clipping).
    // Once an axis reaches the monitor bound, the full-resolution image continues scaling smoothly
    // inside the window anchored under the cursor and pans cleanly along any overflowed axis.
    if (!useMonitorBackdropWindow() && shown) {
        const int effW = effectiveImageWidth();
        const int effH = effectiveImageHeight();
        if (effW > 0 && effH > 0) {
            const WindowRect cur = currentWindowRect();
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
            const double curDispScale = curFitScale * zoomLevel;

            const double newDispScale = std::clamp(curDispScale * factor, minScale, maxDispScale);
            if (std::abs(newDispScale - curDispScale) < 1e-6) return;

            // Image pixel coordinate (relative to image center) currently under the cursor.
            const double imgRelX = (clientX - static_cast<double>(cur.width) * 0.5 - panPxX) / curDispScale;
            const double imgRelY = (clientY - static_cast<double>(cur.height) * 0.5 - panPxY) / curDispScale;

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

            zoomLevel = newZoom;
            if (zoomLevel <= 1.001) {
                panPxX = 0.0;
                panPxY = 0.0;
                panningImage = false;
            } else {
                panPxX = (screenCursorX - static_cast<double>(newX) - static_cast<double>(newW) * 0.5)
                        - imgRelX * newDispScale;
                panPxY = (screenCursorY - static_cast<double>(newY) - static_cast<double>(newH) * 0.5)
                        - imgRelY * newDispScale;
                clampPan(newW, newH);
            }

            if (newW != cur.width || newH != cur.height || newX != cur.x || newY != cur.y) {
                swapToStandby({newX, newY, newW, newH}, std::nullopt);
            } else {
                updateSlotLayout(active(), fbW, fbH);
                needsRender = true;
            }
            return;
        }
    }

    int vpLeft = 0, vpTop = 0, vpW = fbW, vpH = fbH;
    activeImageViewportSize(fbW, fbH, vpLeft, vpTop, vpW, vpH);

    const double minZoom = (useMonitorBackdropWindow() && blackBackground) ? 0.25 : 1.0;
    const double oldZoom = zoomLevel;
    double newZoom = std::clamp(oldZoom * factor, minZoom, 16.0);
    if (std::abs(newZoom - 1.0) < 0.04 && ((oldZoom < 1.0 && factor > 1.0) || (oldZoom > 1.0 && factor < 1.0))) {
        newZoom = 1.0;
    }
    if (std::abs(newZoom - oldZoom) < 1e-4) return;

    const double cursorRelX = (clientX - static_cast<double>(vpLeft)) - static_cast<double>(vpW) * 0.5;
    const double cursorRelY = (clientY - static_cast<double>(vpTop)) - static_cast<double>(vpH) * 0.5;
    const double ratio = newZoom / oldZoom;
    panPxX = cursorRelX - (cursorRelX - panPxX) * ratio;
    panPxY = cursorRelY - (cursorRelY - panPxY) * ratio;
    zoomLevel = newZoom;
    if (zoomLevel <= 1.001) {
        panPxX = 0.0;
        panPxY = 0.0;
        panningImage = false;
    }
    updateSlotLayout(active(), fbW, fbH);
    needsRender = true;
}

void ExplorerWindow::resetZoom() {
    if (thumbnailMode || showingEmptyMessage || !hasLoadedImage) return;
    zoomLevel = 1.0;
    panPxX = 0.0;
    panPxY = 0.0;
    panningImage = false;
    if (!useMonitorBackdropWindow() && shown && activeWindow() != nullptr) {
        const MonitorBounds monitor = monitorForWindow(activeWindow());
        const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect rect = windowRectForImage(effectiveImageWidth(), effectiveImageHeight(), monitor, nonFsMode);
        const WindowRect cur = currentWindowRect();
        if (cur.width != rect.width || cur.height != rect.height) {
            swapToStandby(rect, std::nullopt);
            return;
        }
    }
    updateSlotLayout(active(), active().viewportWidth, active().viewportHeight);
    needsRender = true;
}

void ExplorerWindow::applyTransformChange(const bool dimsChanged) {
    if (thumbnailMode || showingEmptyMessage || !hasLoadedImage || activeWindow() == nullptr) return;
    if (dimsChanged) {
        zoomLevel = 1.0;
        panPxX = 0.0;
        panPxY = 0.0;
        panningImage = false;
    }
    if (dimsChanged && shown && !useMonitorBackdropWindow()) {
        const MonitorBounds monitor = monitorForWindow(activeWindow());
        const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect rect = windowRectForImage(effectiveImageWidth(), effectiveImageHeight(), monitor, nonFsMode);
        swapToStandby(rect, std::nullopt);
    } else if (dimsChanged && shown && useMonitorBackdropWindow() && !blackBackground) {
        const WindowRect monRect{
                fullscreenMonitor.x, fullscreenMonitor.y,
                fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
        swapToStandby(monRect, fittedImageRectInMonitor());
    } else {
        updateSlotLayout(active(), active().viewportWidth, active().viewportHeight);
        needsRender = true;
    }
}

void ExplorerWindow::rotateImage(const int deltaQuad) {
    if (thumbnailMode || showingEmptyMessage || !hasLoadedImage) return;
    viewRotationQuad = (viewRotationQuad + deltaQuad % 4 + 4) % 4;
    applyTransformChange((deltaQuad % 2) != 0);
}

void ExplorerWindow::flipImage(const bool horizontal) {
    if (thumbnailMode || showingEmptyMessage || !hasLoadedImage) return;
    if (horizontal) {
        viewFlipH = !viewFlipH;
        applyTransformChange(false);
    } else {
        viewFlipV = !viewFlipV;
        applyTransformChange(false);
    }
}

void ExplorerWindow::toggleHudPinned() {
    const bool savedHud = hudOverlay.togglePinned();
    updateFolderSettings([savedHud](AppSettings& s) { s.hudPinned = savedHud; });
    needsRender = true;
}

void ExplorerWindow::updateHudOverlay(const int vpW, const int vpH) {
    std::string text;
    float opacity = 0.0f;
    if (hudOverlay.isPinned()) {
        text = buildPinnedHudText();
        opacity = 1.0f;
    } else if (isSelectedThumbRendering()) {
        text = "Rendering thumbnail...";
        opacity = 0.92f;
    }
    hudOverlay.update(engine, scene, text, opacity, vpW, vpH);
}

void ExplorerWindow::toggleBlackBackground() {
    if (thumbnailMode || showingEmptyMessage || activeWindow() == nullptr) return;
    if (!blackBackground && !fullscreen) {
        fullscreenMonitor = monitorForWindow(activeWindow());
    }
    blackBackground = !blackBackground;
    applyBackgroundClearColors();

    const MonitorBounds monitor = fullscreen ? fullscreenMonitor : monitorForWindow(activeWindow());
    if (blackBackground) {
        const WindowRect monRect{
                monitor.x, monitor.y,
                monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
        swapToStandby(monRect, std::nullopt);
    } else if (fullscreen) {
        const WindowRect monRect{
                fullscreenMonitor.x, fullscreenMonitor.y,
                fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
        swapToStandby(monRect, fittedImageRectInMonitor());
    } else {
        const int contentW = (hasLoadedImage && effectiveImageWidth() > 0) ? effectiveImageWidth() : DEFAULT_WINDOW_WIDTH;
        const int contentH = (hasLoadedImage && effectiveImageHeight() > 0) ? effectiveImageHeight() : DEFAULT_WINDOW_HEIGHT;
        const WindowRect rect = windowRectForImage(contentW, contentH, monitor, viewSizeMode);
        swapToStandby(rect, std::nullopt);
    }
    const bool savedBlackBg = blackBackground;
    updateFolderSettings([savedBlackBg](AppSettings& s) { s.blackBackground = savedBlackBg; });
    log(std::string("Black background: ") + (blackBackground ? "ON" : "OFF"));
}

PixelRect ExplorerWindow::fittedImageRectInMonitor() const {
    const int monW = std::max(1, fullscreenMonitor.width);
    const int monH = std::max(1, fullscreenMonitor.height);
    const int effW = effectiveImageWidth();
    const int effH = effectiveImageHeight();
    if (!hasLoadedImage || effW <= 0 || effH <= 0) {
        return {0, 0, monW, monH};
    }
    int fitW = effW;
    int fitH = effH;
    if (viewSizeMode == ViewSizeMode::Fullscreen) {
        const double scale = std::min(
                static_cast<double>(monW) / static_cast<double>(effW),
                static_cast<double>(monH) / static_cast<double>(effH));
        fitW = std::clamp(static_cast<int>(std::lround(effW * scale)), 1, monW);
        fitH = std::clamp(static_cast<int>(std::lround(effH * scale)), 1, monH);
    } else if (viewSizeMode == ViewSizeMode::Fit80) {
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

void ExplorerWindow::uploadDecodedImage(LoadedImage& decoded, const std::string& label, const bool resizeWindow) {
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
            .build(*engine);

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

    newTexture->setImage(*engine, 0, std::move(buffer));
    if (levels > 1) {
        newTexture->generateMipmaps(*engine);
    }
    if (shown) {
        engine->flushAndWait();
    }

    filament::TextureSampler sampler(
            levels > 1 ? filament::TextureSampler::MinFilter::LINEAR_MIPMAP_LINEAR
                       : filament::TextureSampler::MinFilter::LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
    materialInstance->setParameter("picture", newTexture, sampler);

    filament::Texture* previousTexture = imageTexture;
    imageTexture = newTexture;
    imageWidth = decoded.width;
    imageHeight = decoded.height;
    hasLoadedImage = true;
    resetImageTransform();
    animPlayer.setAnimation(std::move(decoded.animation));
    setSceneMode(false);

    bool flushed = false;
    applyBackgroundClearColors();
    if (!shown) {
        updateSlotLayout(active());
        needsRender = true;
    } else if (useMonitorBackdropWindow()) {
        const WindowRect monRect{
                fullscreenMonitor.x, fullscreenMonitor.y,
                fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
        const std::optional<PixelRect> targetClip = blackBackground
                ? std::nullopt
                : std::optional<PixelRect>(fittedImageRectInMonitor());
        const bool clipMatches = targetClip.has_value()
                ? (windowHost.clipRegion(activeSlot) == *targetClip)
                : !windowHost.hasClipRegion(activeSlot);
        if (clipMatches && windowHost.matchesWindowRect(activeSlot, monRect)) {
            updateSlotLayout(active(), monRect.width, monRect.height);
            windowHost.waitVBlank();
            flushed = renderSlot(active(), true, false);
        } else {
            flushed = swapToStandby(monRect, targetClip);
        }
    } else if (resizeWindow) {
        const MonitorBounds monitor = monitorForWindow(activeWindow());
        const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect targetRect = windowRectForImage(imageWidth, imageHeight, monitor, nonFsMode);
        if (windowHost.matchesWindowRect(activeSlot, targetRect) && !windowHost.hasClipRegion(activeSlot)) {
            updateSlotLayout(active(), targetRect.width, targetRect.height);
            windowHost.waitVBlank();
            flushed = renderSlot(active(), true, false);
        } else {
            flushed = swapToStandby(targetRect, std::nullopt);
        }
    } else {
        updateSlotLayout(active());
        windowHost.waitVBlank();
        flushed = renderSlot(active(), true, false);
    }

    if (previousTexture != nullptr) {
        if (!flushed) {
            engine->flushAndWait();
        }
        engine->destroy(previousTexture);
    }

    std::string loadMsg = "Loaded image: " + label + " (" + std::to_string(imageWidth) + "x" + std::to_string(imageHeight);
    if (animPlayer.isAnimated()) {
        loadMsg += ", animated " + std::to_string(animPlayer.frameCount()) + " frames";
    }
    loadMsg += ")";
    log(loadMsg);
}

bool ExplorerWindow::loadImage(const std::filesystem::path& filePath, const bool resizeWindow, const bool updateFolderIndex) {
    if (thumbnailMode) {
        thumbCache.clearPending();
        if (shared != nullptr) {
            shared->mediaArt.cancelWindow(windowId);
        }
    }
    const file_utils::FileStamp loadedStamp = file_utils::readFileStamp(filePath);
    LoadedImage decoded;
    if (std::optional<LoadedImage> prefetched = prefetcher.take(filePath)) {
        decoded = std::move(*prefetched);
    } else {
        decoded = decodeImageFile(filePath, /*decodeAnimation=*/true);
    }
    if (decoded.pixels == nullptr) {
        logError("Failed to decode image: " + utf8FromPath(filePath) + " (" + decoded.error + ")");
        return false;
    }
    currentFilePath = resolveFullPathKeepLink(filePath);  // Delete and rename act on this path.
    currentFileStamp = loadedStamp;
    if (updateFolderIndex) {
        const std::filesystem::path nextDir = currentFilePath.parent_path();
        if (!nextDir.empty() && !pathsEqual(folderIndex.directory(), nextDir)) {
            applyFolderSettings(nextDir);
            applyBackgroundClearColors();
        }
    }
    showingEmptyMessage = false;
    thumbnailMode = false;
    uploadDecodedImage(decoded, utf8FromPath(filePath), resizeWindow);
    updateWindowTitle(currentFilePath);
    if (updateFolderIndex) {
        folderIndex.setCurrentFile(currentFilePath);
        folderWatcher.watch(currentFilePath.parent_path());
    }
    prefetcher.requestNeighbors();
    return true;
}

void ExplorerWindow::navigateFavorite(const int delta) {
    if (delta == 0 || showingEmptyMessage) return;
    reloadFavoritesIfChanged();
    if (favorites.empty()) return;

    if (thumbnailMode) {
        if (thumbFiles.size() <= thumbDirCount) return;
        const size_t imgCount = thumbFiles.size() - thumbDirCount;
        const int direction = delta > 0 ? 1 : -1;
        const int steps = std::abs(delta);
        size_t cur = (thumbSelected >= thumbDirCount)
                ? (thumbSelected - thumbDirCount)
                : (direction > 0 ? imgCount - 1 : 0);

        size_t targetImgIdx = cur;
        bool foundAny = false;
        for (int s = 0; s < steps; s++) {
            bool stepFound = false;
            for (size_t offset = 1; offset <= imgCount; offset++) {
                const auto idx = static_cast<size_t>(
                        (static_cast<std::ptrdiff_t>(cur) + direction * static_cast<std::ptrdiff_t>(offset) +
                         static_cast<std::ptrdiff_t>(imgCount)) % static_cast<std::ptrdiff_t>(imgCount));
                if (favorites.contains(thumbFiles[thumbDirCount + idx])) {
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
            selectThumbnailIndex(thumbDirCount + targetImgIdx, true);
        }
        return;
    }

    const std::vector<std::filesystem::path> files = folderIndex.allFiles();
    if (files.empty()) return;

    const size_t total = files.size();
    const int direction = delta > 0 ? 1 : -1;
    const int steps = std::abs(delta);
    size_t cur = std::min(folderIndex.currentIndex(), total - 1);

    size_t targetIdx = cur;
    bool foundAny = false;
    for (int s = 0; s < steps; s++) {
        bool stepFound = false;
        for (size_t offset = 1; offset <= total; offset++) {
            const auto idx = static_cast<size_t>(
                    (static_cast<std::ptrdiff_t>(cur) + direction * static_cast<std::ptrdiff_t>(offset) +
                     static_cast<std::ptrdiff_t>(total)) % static_cast<std::ptrdiff_t>(total));
            if (favorites.contains(files[idx])) {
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

    if (hasLoadedImage && !currentFilePath.empty() && pathsEqual(files[targetIdx], currentFilePath)) {
        return;
    }
    // Try targetIdx first, and if it fails to decode, continue scanning favorites in direction.
    for (size_t offset = 0; offset < total; offset++) {
        const auto idx = static_cast<size_t>(
                (static_cast<std::ptrdiff_t>(targetIdx) + direction * static_cast<std::ptrdiff_t>(offset) +
                 static_cast<std::ptrdiff_t>(total)) % static_cast<std::ptrdiff_t>(total));
        if (!favorites.contains(files[idx])) continue;
        if (hasLoadedImage && !currentFilePath.empty() && pathsEqual(files[idx], currentFilePath)) {
            return;
        }
        if (const std::optional<std::filesystem::path> chosen = folderIndex.selectIndex(idx);
            chosen.has_value() && loadImage(*chosen, !fullscreen, false)) {
            return;
        }
    }
}

void ExplorerWindow::navigateFolder(const int delta) {
    if (delta == 0) return;
    if (!folderIndex.isReady()) {
        showToast("Indexing Folder", "Please wait while files are scanned.", ModalTone::Warning);
        return;
    }
    const size_t total = folderIndex.imageCount();
    if (total <= 1) return;

    const int direction = delta > 0 ? 1 : -1;
    int stepDelta = delta;
    for (size_t attempt = 0; attempt < total; attempt++) {
        const std::optional<std::filesystem::path> nextPath = folderIndex.step(stepDelta);
        if (!nextPath.has_value()) return;
        if (loadImage(*nextPath, !fullscreen, false)) return;
        stepDelta = direction;
    }
}

void ExplorerWindow::syncFavoritesToSiblingWindows() {
    if (shared == nullptr) return;
    for (const auto& win : shared->windows) {
        if (!win || win.get() == this || win->destroyed || win->closeRequested) continue;
        win->favorites.syncFrom(favorites);
        win->invalidateFavoritesCache();
        if (win->thumbnailMode && win->thumbFavoritesOnly) {
            win->syncThumbFilesFromFolderIndex(std::nullopt, win->thumbSelected);
            win->ensureSelectedThumbVisible(win->active().viewportWidth, win->active().viewportHeight);
            win->thumbQueueDirty = true;
            win->thumbGridDirty = true;
        } else if (win->thumbnailMode) {
            win->thumbGridDirty = true;
        }
        win->starDirty = true;
        win->uiDirty = true;
        win->needsRender = true;
        // Present immediately so a background Explorer window behind the Image Viewer
        // latches the updated star overlay in Windows DWM on the very same keystroke.
        if (win->shown && win->activeWindow() != nullptr) {
            win->renderSlot(win->active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
        }
    }
}

void ExplorerWindow::pollExternalFavoritesChange(const bool force) {
    if (destroyed || closeRequested) return;
    const auto now = std::chrono::steady_clock::now();
    if (!force && lastFavoritesPollTime.time_since_epoch().count() != 0 &&
        (now - lastFavoritesPollTime) < std::chrono::milliseconds(250)) {
        return;
    }
    lastFavoritesPollTime = now;
    if (!favorites.reloadIfChanged()) return;

    invalidateFavoritesCache();
    if (thumbnailMode && thumbFavoritesOnly) {
        syncThumbFilesFromFolderIndex(std::nullopt, thumbSelected);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
    } else if (thumbnailMode) {
        thumbGridDirty = true;
    }
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::toggleFavorite() {
    const std::filesystem::path target = activeContextFilePath();
    if (target.empty()) return;
    const std::optional<bool> toggled = favorites.toggle(target);
    if (!toggled.has_value()) {
        showToast("Favorites Not Changed", "Could not read your favorites file. Try again in a moment.",
                ModalTone::Danger, 3000);
        return;
    }
    const bool isNowFav = *toggled;
    invalidateFavoritesCache();
    if (thumbnailMode && thumbFavoritesOnly && !isNowFav) {
        syncThumbFilesFromFolderIndex(std::nullopt, thumbSelected);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
    } else if (thumbnailMode) {
        thumbGridDirty = true;
    }
    starDirty = true;
    needsRender = true;

    syncFavoritesToSiblingWindows();

    log(std::string(isNowFav ? "Favorited: " : "Unfavorited: ") + utf8FromPath(target));
}

bool ExplorerWindow::hasFavoritesInFolder(const std::filesystem::path& activeDir) const {
    if (activeDir.empty() || favorites.empty()) return false;
    if (cachedHasFavGen == favoritesMutationGen && cachedHasFavDir == activeDir) {
        return cachedHasFavResult;
    }
    const std::string activeKey = FavoritesStore::normalizeKey(activeDir);
    bool found = false;
    for (const std::filesystem::path& entry : favorites.entries()) {
        const std::filesystem::path parent = stripTrailingSeparators(entry.parent_path());
        if (!parent.empty() && FavoritesStore::normalizeKey(parent) == activeKey) {
            found = true;
            break;
        }
    }
    cachedHasFavDir = activeDir;
    cachedHasFavGen = favoritesMutationGen;
    cachedHasFavResult = found;
    return found;
}

std::vector<std::filesystem::path> ExplorerWindow::favoritesInCurrentFolder() const {
    const std::filesystem::path activeDir = activeFolderPath();
    if (activeDir.empty() || favorites.empty()) return {};
    const std::string activeKey = FavoritesStore::normalizeKey(activeDir);
    std::vector<std::filesystem::path> matching;
    for (const std::filesystem::path& entry : favorites.entries()) {
        const std::filesystem::path parent = stripTrailingSeparators(entry.parent_path());
        if (!parent.empty() && FavoritesStore::normalizeKey(parent) == activeKey) {
            matching.push_back(entry);
        }
    }
    return matching;
}

void ExplorerWindow::showEmptyFolderMessage() {
    thumbCache.clearPending();
    constexpr int CARD_W = 560;
    constexpr int CARD_H = 220;

    std::vector<uint8_t> rgba = renderEmptyFolderCardRgba(CARD_W, CARD_H);
    filament::Texture* newTexture = filament::Texture::Builder()
            .width(static_cast<uint32_t>(CARD_W))
            .height(static_cast<uint32_t>(CARD_H))
            .levels(1)
            .sampler(filament::Texture::Sampler::SAMPLER_2D)
            .format(filament::Texture::InternalFormat::SRGB8_A8)
            .build(*engine);

    newTexture->setImage(*engine, 0,
            pixelBufferFromVector(std::move(rgba),
                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    if (shown) {
        engine->flushAndWait();
    }

    filament::TextureSampler sampler(
            filament::TextureSampler::MinFilter::LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
    materialInstance->setParameter("picture", newTexture, sampler);

    filament::Texture* previousTexture = imageTexture;
    imageTexture = newTexture;
    imageWidth = CARD_W;
    imageHeight = CARD_H;
    hasLoadedImage = false;
    showingEmptyMessage = true;
    thumbnailMode = false;
    fullscreen = false;
    slideshow.stop();
    animPlayer.clear();
    currentFilePath.clear();
    thumbFiles.clear();
    thumbFilenamesUtf8.clear();
    thumbSelected = 0;
    thumbSelection.clear();

    setSceneMode(false);
    starDirty = true;
    applyBackgroundClearColors();

    const MonitorBounds monitor = monitorForWindow(activeWindow());
    const WindowRect targetRect = centeredWindowRect(CARD_W, CARD_H, monitor);
    bool flushed = false;
    if (shown) {
        if (windowHost.matchesWindowRect(activeSlot, targetRect) && !windowHost.hasClipRegion(activeSlot)) {
            updateSlotLayout(active(), targetRect.width, targetRect.height);
            windowHost.waitVBlank();
            flushed = renderSlot(active(), true, false);
        } else {
            flushed = swapToStandby(targetRect, std::nullopt);
        }
    }

    if (previousTexture != nullptr) {
        if (!flushed) {
            engine->flushAndWait();
        }
        engine->destroy(previousTexture);
    }

    const std::filesystem::path dir = folderIndex.directory();
    std::string title = "epsydo - No images";
    if (!dir.empty() && !dir.filename().empty()) {
        title = utf8FromPath(dir.filename()) + " (empty)";
    }
    currentTitle = std::move(title);
    windowHost.setTitle(currentTitle);
    windowHost.setWindowIconForPath(dir, /*isDirectory=*/true);
    if (windowHost.isMetadataWindowOpen()) {
        refreshMetadataWindow();
    }
}

bool ExplorerWindow::loadNextNonPendingImage(const std::unordered_set<std::string>& pendingKeys) {
    const std::vector<std::filesystem::path> files = folderIndex.allFiles();
    if (files.empty()) return false;
    const size_t total = files.size();
    const size_t startIdx = std::min(folderIndex.currentIndex(), total - 1);
    for (size_t offset = 0; offset < total; offset++) {
        const size_t idx = (startIdx + offset) % total;
        const std::string key = FavoritesStore::normalizeKey(files[idx]);
        if (pendingKeys.find(key) != pendingKeys.end()) continue;
        const std::optional<std::filesystem::path> chosen = folderIndex.selectIndex(idx);
        if (chosen.has_value() && loadImage(*chosen, !fullscreen, false)) {
            return true;
        }
    }
    return false;
}

void ExplorerWindow::setViewSizeMode(const ViewSizeMode targetMode) {
    if (showingEmptyMessage || activeWindow() == nullptr) return;
    if (thumbnailMode) {
        // Image size/fullscreen shortcuts in Explorer only apply when a supported image is selected;
        // never trigger generic shell file execution (e.g. launching an .exe or script).
        if (thumbSelection.empty() || thumbSelected >= thumbFiles.size() || isThumbDirectory(thumbSelected)) {
            return;
        }
        if (!FolderIndex::isSupportedImageExtension(thumbFiles[thumbSelected])) {
            return;
        }
        exitThumbnailModeAndOpenSelected(false, targetMode, false);
        return;
    }
    if (viewSizeMode == targetMode && fullscreen == (targetMode == ViewSizeMode::Fullscreen)) {
        return;
    }

    const MonitorBounds monitor = (fullscreen || blackBackground)
            ? fullscreenMonitor
            : monitorForWindow(activeWindow());
    viewSizeMode = targetMode;
    fullscreen = (targetMode == ViewSizeMode::Fullscreen);
    if (fullscreen || blackBackground) {
        fullscreenMonitor = monitor;
        const WindowRect monRect{
                fullscreenMonitor.x, fullscreenMonitor.y,
                fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
        const std::optional<PixelRect> targetClip = blackBackground
                ? std::nullopt
                : std::optional<PixelRect>(fittedImageRectInMonitor());
        const bool clipMatches = targetClip.has_value()
                ? (windowHost.clipRegion(activeSlot) == *targetClip)
                : !windowHost.hasClipRegion(activeSlot);
        if (clipMatches && windowHost.matchesWindowRect(activeSlot, monRect)) {
            updateSlotLayout(active(), monRect.width, monRect.height);
            windowHost.waitVBlank();
            renderSlot(active(), true, false);
        } else {
            swapToStandby(monRect, targetClip);
        }
    } else {
        const int contentW = (hasLoadedImage && effectiveImageWidth() > 0) ? effectiveImageWidth() : DEFAULT_WINDOW_WIDTH;
        const int contentH = (hasLoadedImage && effectiveImageHeight() > 0) ? effectiveImageHeight() : DEFAULT_WINDOW_HEIGHT;
        const WindowRect rect = windowRectForImage(contentW, contentH, monitor, targetMode);
        swapToStandby(rect, std::nullopt);
    }
    const int savedMode = (viewSizeMode == ViewSizeMode::Fullscreen) ? 1
            : (viewSizeMode == ViewSizeMode::Actual ? 2 : 0);
    updateFolderSettings([savedMode](AppSettings& s) { s.viewSizeMode = savedMode; });
    const char* modeName = targetMode == ViewSizeMode::Fullscreen ? "Fullscreen"
            : (targetMode == ViewSizeMode::Actual ? "Actual Size" : "Fit 80%");
    log(std::string("View size mode: ") + modeName);
}

void ExplorerWindow::cycleViewSizeMode() {
    if (showingEmptyMessage || activeWindow() == nullptr) return;
    if (thumbnailMode) {
        setViewSizeMode(ViewSizeMode::Fullscreen);
        return;
    }
    switch (viewSizeMode) {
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

