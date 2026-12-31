#include "explorer_window.h"

#include <filament/Box.h>
#include <filament/Camera.h>
#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/MaterialInstance.h>
#include <filament/RenderableManager.h>
#include <filament/Renderer.h>
#include <filament/Scene.h>
#include <filament/SwapChain.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>
#include <filament/TransformManager.h>
#include <filament/VertexBuffer.h>
#include <filament/View.h>
#include <filament/Viewport.h>
#include <math/mat4.h>
#include <math/vec3.h>
#include <utils/EntityManager.h>

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <random>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

using filament::math::float3;
using filament::math::mat4f;

// =============================================================================
// Polymorphic view modes: ImageViewMode & EmptyFolderViewMode
// =============================================================================

IViewMode& ExplorerWindow::activeViewMode() {
    static EmptyFolderViewMode sEmptyMode;
    static ExplorerViewMode sExplorerMode;
    static ImageViewMode sImageMode;
    if (showingEmptyMessage) return sEmptyMode;
    if (thumbnailMode) return sExplorerMode;
    return sImageMode;
}

const IViewMode& ExplorerWindow::activeViewMode() const {
    static const EmptyFolderViewMode sEmptyMode;
    static const ExplorerViewMode sExplorerMode;
    static const ImageViewMode sImageMode;
    if (showingEmptyMessage) return sEmptyMode;
    if (thumbnailMode) return sExplorerMode;
    return sImageMode;
}

std::filesystem::path ExplorerWindow::activeContextPath() const {
    return activeViewMode().activeContextPath(*this);
}

std::string ExplorerWindow::buildPinnedHudText() {
    return activeViewMode().buildPinnedHudText(*this);
}

void ExplorerWindow::handleExternalFolderChange() {
    activeViewMode().onExternalFolderChange(*this);
}

void ExplorerWindow::handleDisplayChanged() {
    activeViewMode().onDisplayChanged(*this);
}

void ImageViewMode::onTick(ExplorerWindow& app) {
    app.advanceAnimationIfDue();
    app.advanceSlideshowIfDue();
}

void ImageViewMode::onExternalFolderChange(ExplorerWindow& app) {
    if (app.transferInProgress) return;
    const std::filesystem::path watchedDir = app.activeFolderPath();
    if (watchedDir.empty()) return;

    const std::filesystem::path prevImgFocus = app.activeContextFilePath();
    const std::optional<std::filesystem::path> focus =
            prevImgFocus.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevImgFocus);
    app.folderIndex.refresh(focus);
    const std::vector<std::filesystem::path> latestDirs = app.folderIndex.allDirectories();
    const std::vector<std::filesystem::path> latest = app.folderIndex.allFiles();
    const std::vector<std::filesystem::path> latestOther = app.folderIndex.allOtherFiles();
    app.reloadFavoritesIfChanged();
    log("External folder change in " + utf8FromPath(watchedDir)
            + " (images=" + std::to_string(latest.size())
            + ", dirs=" + std::to_string(latestDirs.size())
            + ", other=" + std::to_string(latestOther.size()) + ")");

    if (latest.empty()) {
        app.showEmptyFolderMessage();
        return;
    }

    const bool stillPresent = !app.currentFilePath.empty() && std::any_of(
            latest.begin(), latest.end(),
            [&](const std::filesystem::path& p) { return pathsEqual(p, app.currentFilePath); });
    if (stillPresent) {
        app.prefetcher.invalidateAll();
        const file_utils::FileStamp latestStamp = file_utils::readFileStamp(app.currentFilePath);
        if (app.currentFileStamp.valid && latestStamp.valid && latestStamp != app.currentFileStamp) {
            app.loadImage(app.currentFilePath, /*resizeWindow=*/false, /*updateFolderIndex=*/false);
            return;
        }
        app.prefetcher.requestNeighbors();
        app.starDirty = true;
        app.needsRender = true;
        return;
    }

    size_t idx = app.folderIndex.currentIndex();
    for (size_t attempt = 0; attempt < latest.size(); attempt++) {
        const std::optional<std::filesystem::path> nextPath = app.folderIndex.selectIndex(idx % latest.size());
        if (nextPath.has_value() && app.loadImage(*nextPath, !app.fullscreen, false)) {
            return;
        }
        idx++;
    }
    app.showEmptyFolderMessage();
}

void ImageViewMode::onDisplayChanged(ExplorerWindow& app) {
    if (app.activeWindow() == nullptr) return;
    const MonitorBounds monitor = monitorForWindow(app.activeWindow());
    log("Display configuration changed: active monitor " + std::to_string(monitor.width)
            + "x" + std::to_string(monitor.height)
            + " at (" + std::to_string(monitor.x) + "," + std::to_string(monitor.y) + ")");
    if (app.fullscreen || app.blackBackground) {
        app.fullscreenMonitor = monitor;
        const WindowRect monRect{
                monitor.x, monitor.y,
                monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
        const std::optional<PixelRect> targetClip = app.blackBackground
                ? std::nullopt
                : std::optional<PixelRect>(app.fittedImageRectInMonitor());
        app.swapToStandby(monRect, targetClip);
    } else {
        app.needsRender = true;
    }
}

void ImageViewMode::onDeleteAction(ExplorerWindow& app) {
    const std::filesystem::path target = activeContextPath(app);
    if (target.empty()) return;
    app.confirmAndDelete({target}, [&app, target](const DeleteResult& result) {
        if (std::find(result.deleted.begin(), result.deleted.end(), target) == result.deleted.end()) return;
        if (app.thumbnailMode) return;

        const size_t remainingImgs = app.folderIndex.imageCount();
        if (remainingImgs == 0) {
            app.showEmptyFolderMessage();
            return;
        }

        size_t idx = app.folderIndex.currentIndex();
        for (size_t attempt = 0; attempt < remainingImgs; attempt++) {
            const std::optional<std::filesystem::path> nextPath = app.folderIndex.selectIndex(idx % remainingImgs);
            if (nextPath.has_value() && app.loadImage(*nextPath, !app.fullscreen, false)) {
                return;
            }
            idx++;
        }
        app.showEmptyFolderMessage();
    });
}

void ImageViewMode::onScroll(ExplorerWindow& app, double, const double yoffset) {
    if (app.hasLoadedImage) {
        double cx = 0.0;
        double cy = 0.0;
        glfwGetCursorPos(app.activeWindow(), &cx, &cy);
        const double stepFactor = std::pow(1.15, yoffset);
        app.enqueueCommand(WindowCommand::zoomAt(stepFactor, cx, cy));
    }
}

void ImageViewMode::onKey(ExplorerWindow& app, const int key, int, const int action, const int mods) {
    if (app.handleSharedViewKey(key, action, mods)) return;
    const bool noMods = (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    const bool ctrlOnly = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;

    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_K && noMods) {
            app.enqueueCommand(WindowCommandKind::ToggleAnimPause);
            return;
        }
        if (key == GLFW_KEY_R && noMods) {
            app.enqueueCommand(WindowCommand::withDelta(
                    WindowCommandKind::RotateImage, ((mods & GLFW_MOD_SHIFT) != 0) ? -1 : 1));
            return;
        }
        if (key == GLFW_KEY_H && noMods) {
            app.enqueueCommand(WindowCommandKind::FlipH);
            return;
        }
        if (key == GLFW_KEY_V && noMods) {
            app.enqueueCommand(WindowCommandKind::FlipV);
            return;
        }
        if ((key == GLFW_KEY_0 || key == GLFW_KEY_KP_0) && (noMods || ctrlOnly)) {
            app.enqueueCommand(WindowCommandKind::ResetZoom);
            return;
        }
        if (key == GLFW_KEY_ESCAPE) {
            if (app.openDropdown != ExplorerDropdownKind::None) {
                app.closeDropdown();
            } else if (app.tabDragging) {
                app.cancelTabDrag();
            } else if (app.windowHost.isMetadataWindowOpen()) {
                app.closeMetadataWindow();
            } else if (app.slideshowActive) {
                app.stopSlideshow(true);
            } else if (app.launchedIntoExplorer) {
                app.enqueueCommand(WindowCommandKind::ToggleThumbnailMode);
            } else {
                app.closeRequested = true;
            }
            return;
        }
    }

    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if (noMods) {
            if (key == GLFW_KEY_PERIOD) {
                app.enqueueCommand(WindowCommand::withDelta(WindowCommandKind::StepAnimFrame, 1));
                return;
            }
            if (key == GLFW_KEY_COMMA) {
                app.enqueueCommand(WindowCommand::withDelta(WindowCommandKind::StepAnimFrame, -1));
                return;
            }
        }
        if (key == GLFW_KEY_EQUAL || key == GLFW_KEY_KP_ADD) {
            app.enqueueCommand(WindowCommand::zoomAt(
                    1.2,
                    static_cast<double>(app.active().viewportWidth) * 0.5,
                    static_cast<double>(app.active().viewportHeight) * 0.5));
            return;
        }
        if (key == GLFW_KEY_MINUS || key == GLFW_KEY_KP_SUBTRACT) {
            app.enqueueCommand(WindowCommand::zoomAt(
                    1.0 / 1.2,
                    static_cast<double>(app.active().viewportWidth) * 0.5,
                    static_cast<double>(app.active().viewportHeight) * 0.5));
            return;
        }
        if (key == GLFW_KEY_RIGHT) {
            app.enqueueCommand(WindowCommand::withDelta(WindowCommandKind::StepImage, 1));
        } else if (key == GLFW_KEY_LEFT) {
            app.enqueueCommand(WindowCommand::withDelta(WindowCommandKind::StepImage, -1));
        }
    }
}

std::filesystem::path ImageViewMode::activeContextPath(const ExplorerWindow& app) const {
    return app.currentFilePath;
}

std::string ImageViewMode::buildPinnedHudText(ExplorerWindow& app) const {
    if (!app.hasLoadedImage) return "No image";
    std::string label;
    if (app.folderIndex.isReady()) {
        const size_t total = app.folderIndex.imageCount();
        if (total > 0) {
            label = std::to_string(app.folderIndex.currentIndex() + 1) + " / " + std::to_string(total) + "  |  ";
        }
    } else {
        label = "Indexing...  |  ";
    }
    label += utf8FromPath(app.currentFilePath.filename());
    label += "  (" + std::to_string(app.effectiveImageWidth()) + "x" + std::to_string(app.effectiveImageHeight()) + ")";
    if (std::abs(app.zoomLevel - 1.0) > 0.01) {
        label += "  " + std::to_string(static_cast<int>(std::lround(app.zoomLevel * 100.0))) + "%";
    }
    if (app.viewRotationQuad != 0) {
        label += "  " + std::to_string(app.viewRotationQuad * 90) + "\xC2\xB0";
    }
    if (app.activeAnimation.has_value() && app.activeAnimation->isAnimated()) {
        label += app.animPaused ? "  [Paused]" : "  [Anim]";
    }
    if (app.slideshowActive) label += "  [Slideshow]";
    return label;
}

void EmptyFolderViewMode::onTick(ExplorerWindow&) {}

void EmptyFolderViewMode::onExternalFolderChange(ExplorerWindow& app) {
    if (app.transferInProgress) return;
    const std::filesystem::path watchedDir = app.activeFolderPath();
    if (watchedDir.empty()) return;

    app.folderIndex.refresh(std::nullopt);
    const std::vector<std::filesystem::path> latestDirs = app.folderIndex.allDirectories();
    const std::vector<std::filesystem::path> latest = app.folderIndex.allFiles();
    const std::vector<std::filesystem::path> latestOther = app.folderIndex.allOtherFiles();
    app.reloadFavoritesIfChanged();
    log("External folder change in " + utf8FromPath(watchedDir)
            + " (images=" + std::to_string(latest.size())
            + ", dirs=" + std::to_string(latestDirs.size())
            + ", other=" + std::to_string(latestOther.size()) + ")");

    if (!latest.empty()) {
        for (size_t i = 0; i < latest.size(); i++) {
            if (const std::optional<std::filesystem::path> chosen = app.folderIndex.selectIndex(i);
                chosen.has_value() && app.loadImage(*chosen, true, false)) {
                return;
            }
        }
    }
    if (!latestDirs.empty() || !latestOther.empty()) {
        app.navigateThumbnailDirectory(watchedDir);
    }
}

void EmptyFolderViewMode::onDisplayChanged(ExplorerWindow& app) {
    if (app.activeWindow() == nullptr) return;
    const MonitorBounds monitor = monitorForWindow(app.activeWindow());
    log("Display configuration changed: active monitor " + std::to_string(monitor.width)
            + "x" + std::to_string(monitor.height)
            + " at (" + std::to_string(monitor.x) + "," + std::to_string(monitor.y) + ")");
    app.needsRender = true;
}

void EmptyFolderViewMode::onDeleteAction(ExplorerWindow&) {}

void EmptyFolderViewMode::onScroll(ExplorerWindow&, double, double) {}

void EmptyFolderViewMode::onKey(ExplorerWindow& app, const int key, int, const int action, const int mods) {
    if (app.handleSharedViewKey(key, action, mods)) return;
    if (action == GLFW_PRESS && key == GLFW_KEY_ESCAPE) {
        if (app.openDropdown != ExplorerDropdownKind::None) {
            app.closeDropdown();
        } else if (app.windowHost.isMetadataWindowOpen()) {
            app.closeMetadataWindow();
        } else if (app.launchedIntoExplorer) {
            app.enqueueCommand(WindowCommandKind::ToggleThumbnailMode);
        } else {
            app.closeRequested = true;
        }
    }
}

std::filesystem::path EmptyFolderViewMode::activeContextPath(const ExplorerWindow&) const {
    return {};
}

std::string EmptyFolderViewMode::buildPinnedHudText(ExplorerWindow&) const {
    return "No image";
}

// =============================================================================
// ExplorerWindow image view & rendering methods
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
    if (!filePath.empty()) {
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
    if (!slideshowActive) return;
    slideshowActive = false;
    slideshowOrder.clear();
    slideshowPos = 0;
}

void ExplorerWindow::rebuildSlideshowOrder() {
    slideshowOrder = folderIndex.allFiles();
    slideshowPos = 0;
    if (slideshowOrder.size() <= 1) return;
    if (slideshowShuffle) {
        std::random_device rd;
        std::mt19937 rng(rd());
        std::shuffle(slideshowOrder.begin(), slideshowOrder.end(), rng);
        // Put current image first so the very next step advances cleanly to a new image.
        for (size_t i = 0; i < slideshowOrder.size(); i++) {
            if (pathsEqual(slideshowOrder[i], currentFilePath)) {
                std::swap(slideshowOrder[0], slideshowOrder[i]);
                break;
            }
        }
    } else {
        for (size_t i = 0; i < slideshowOrder.size(); i++) {
            if (pathsEqual(slideshowOrder[i], currentFilePath)) {
                slideshowPos = i;
                break;
            }
        }
    }
}

void ExplorerWindow::toggleSlideshow() {
    if (showingEmptyMessage) return;
    if (slideshowActive) {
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
    slideshowActive = true;
    rebuildSlideshowOrder();
    nextSlideshowTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(slideshowIntervalMs);
    const int secs = std::max(1, slideshowIntervalMs / 1000);
    log("Slideshow: ON (" + std::to_string(secs) + "s" + (slideshowShuffle ? ", shuffle" : "") + ")");
}

void ExplorerWindow::setSlideshowInterval(const int ms) {
    slideshowIntervalMs = std::clamp(ms, 500, 60000);
    if (slideshowActive) {
        nextSlideshowTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(slideshowIntervalMs);
    }
    const int savedInterval = slideshowIntervalMs;
    updateFolderSettings([savedInterval](AppSettings& s) { s.slideshowIntervalMs = savedInterval; });
    showToast("Slideshow Interval", std::to_string(slideshowIntervalMs / 1000) + " seconds per image", ModalTone::Info);
}

void ExplorerWindow::toggleSlideshowShuffle() {
    slideshowShuffle = !slideshowShuffle;
    if (slideshowActive) {
        rebuildSlideshowOrder();
    }
    const bool savedShuffle = slideshowShuffle;
    updateFolderSettings([savedShuffle](AppSettings& s) { s.slideshowShuffle = savedShuffle; });
    showToast("Slideshow Shuffle", slideshowShuffle ? "Shuffle enabled" : "Shuffle disabled", ModalTone::Info);
}

void ExplorerWindow::advanceSlideshowIfDue() {
    if (!slideshowActive || thumbnailMode || showingEmptyMessage || transferInProgress) return;
    const auto now = std::chrono::steady_clock::now();
    if (now < nextSlideshowTime) return;
    nextSlideshowTime = now + std::chrono::milliseconds(slideshowIntervalMs);

    if (slideshowShuffle) {
        if (slideshowOrder.size() <= 1) {
            rebuildSlideshowOrder();
            if (slideshowOrder.size() <= 1) {
                stopSlideshow(false);
                return;
            }
        }
        for (size_t attempt = 0; attempt < slideshowOrder.size(); attempt++) {
            slideshowPos++;
            if (slideshowPos >= slideshowOrder.size()) {
                rebuildSlideshowOrder();
                slideshowPos = (slideshowOrder.size() > 1) ? 1 : 0;
            }
            const std::filesystem::path& nextFile = slideshowOrder[slideshowPos];
            if (selectFolderIndexByPath(nextFile) && loadImage(nextFile, !fullscreen, false)) {
                return;
            }
        }
    } else {
        navigateFolder(1);
    }
}

void ExplorerWindow::uploadAnimationFrame(const size_t frameIdx) {
    if (!activeAnimation.has_value() || imageTexture == nullptr || engine == nullptr) return;
    if (frameIdx >= activeAnimation->frames.size()) return;
    const AnimationFrame& frame = activeAnimation->frames[frameIdx];
    if (frame.rgba.empty()) return;

    imageTexture->setImage(*engine, 0,
            pixelBufferFromVector(std::vector<uint8_t>(frame.rgba),
                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    animFrameIndex = frameIdx;
    needsRender = true;
}

void ExplorerWindow::advanceAnimationIfDue() {
    if (thumbnailMode || showingEmptyMessage || animPaused || !activeAnimation.has_value() ||
        !activeAnimation->isAnimated()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < nextAnimFrameTime) return;
    const size_t nextIdx = (animFrameIndex + 1) % activeAnimation->frames.size();
    uploadAnimationFrame(nextIdx);
    const int delayMs = std::clamp(activeAnimation->frames[nextIdx].delayMs, 16, 10000);
    nextAnimFrameTime = now + std::chrono::milliseconds(delayMs);
}

void ExplorerWindow::toggleAnimPause() {
    if (thumbnailMode || showingEmptyMessage || !activeAnimation.has_value() || !activeAnimation->isAnimated()) {
        return;
    }
    animPaused = !animPaused;
    if (!animPaused) {
        const int delayMs = std::clamp(activeAnimation->frames[animFrameIndex].delayMs, 16, 10000);
        nextAnimFrameTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
    }
}

void ExplorerWindow::stepAnimationFrame(const int delta) {
    if (delta == 0 || thumbnailMode || showingEmptyMessage ||
        !activeAnimation.has_value() || !activeAnimation->isAnimated()) {
        return;
    }
    animPaused = true;
    const auto count = static_cast<std::ptrdiff_t>(activeAnimation->frames.size());
    std::ptrdiff_t next = (static_cast<std::ptrdiff_t>(animFrameIndex) + delta) % count;
    if (next < 0) next += count;
    uploadAnimationFrame(static_cast<size_t>(next));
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
    // mouse-wheel scaling resizes the borderless window itself (aspect-locked, anchored under cursor)
    // between MIN_WINDOW_SIZE and the monitor work area. Once the window reaches max monitor size,
    // further scroll-up smoothly zooms into the image; scrolling back down unzooms to 1.0 first,
    // then shrinks the window cleanly with zero empty borders.
    if (!useMonitorBackdropWindow() && shown) {
        const int effW = effectiveImageWidth();
        const int effH = effectiveImageHeight();
        if (effW > 0 && effH > 0) {
            const WindowRect cur = currentWindowRect();
            const platform::Rect work = platform::monitorWorkAreaAtPoint(
                    cur.x + cur.width / 2, cur.y + cur.height / 2);
            const int monW = std::max(MIN_WINDOW_SIZE, work.width > 0 ? work.width : 1920);
            const int monH = std::max(MIN_WINDOW_SIZE, work.height > 0 ? work.height : 1080);

            const double maxScale = std::min(
                    static_cast<double>(monW) / static_cast<double>(effW),
                    static_cast<double>(monH) / static_cast<double>(effH));
            const int maxWinW = std::clamp(static_cast<int>(std::lround(effW * maxScale)), MIN_WINDOW_SIZE, monW);
            const int maxWinH = std::clamp(static_cast<int>(std::lround(effH * maxScale)), MIN_WINDOW_SIZE, monH);

            double minScale = std::max(
                    static_cast<double>(MIN_WINDOW_SIZE) / static_cast<double>(effW),
                    static_cast<double>(MIN_WINDOW_SIZE) / static_cast<double>(effH));
            if (minScale > maxScale) minScale = maxScale;

            double remainingFactor = factor;

            // If currently zoomed inside the window (> 1.0), scrolling down unzooms to 1.0 first.
            if (zoomLevel > 1.001 && remainingFactor < 1.0) {
                const double targetZoom = zoomLevel * remainingFactor;
                if (targetZoom > 1.02) {
                    const double oldZoom = zoomLevel;
                    const double cursorRelX = clientX - static_cast<double>(fbW) * 0.5;
                    const double cursorRelY = clientY - static_cast<double>(fbH) * 0.5;
                    const double ratio = targetZoom / oldZoom;
                    panPxX = cursorRelX - (cursorRelX - panPxX) * ratio;
                    panPxY = cursorRelY - (cursorRelY - panPxY) * ratio;
                    zoomLevel = targetZoom;
                    updateSlotLayout(active(), fbW, fbH);
                    needsRender = true;
                    return;
                }
                remainingFactor = targetZoom;
                zoomLevel = 1.0;
                panPxX = 0.0;
                panPxY = 0.0;
                panningImage = false;
                if (remainingFactor >= 0.98) {
                    updateSlotLayout(active(), fbW, fbH);
                    needsRender = true;
                    return;
                }
            }

            const bool atMaxWin = (cur.width >= maxWinW - 1 && cur.height >= maxWinH - 1);
            if (zoomLevel <= 1.001 && (remainingFactor < 1.0 || !atMaxWin)) {
                const double curScale = std::min(
                        static_cast<double>(std::max(1, cur.width)) / static_cast<double>(effW),
                        static_cast<double>(std::max(1, cur.height)) / static_cast<double>(effH));
                const double newScale = std::clamp(curScale * remainingFactor, minScale, maxScale);
                const int newW = std::clamp(static_cast<int>(std::lround(effW * newScale)), MIN_WINDOW_SIZE, maxWinW);
                const int newH = std::clamp(static_cast<int>(std::lround(effH * newScale)), MIN_WINDOW_SIZE, maxWinH);

                if (newW != cur.width || newH != cur.height) {
                    const double fracX = std::clamp(clientX / static_cast<double>(std::max(1, cur.width)), 0.0, 1.0);
                    const double fracY = std::clamp(clientY / static_cast<double>(std::max(1, cur.height)), 0.0, 1.0);
                    const double screenCursorX = static_cast<double>(cur.x) + clientX;
                    const double screenCursorY = static_cast<double>(cur.y) + clientY;
                    int newX = static_cast<int>(std::lround(screenCursorX - fracX * static_cast<double>(newW)));
                    int newY = static_cast<int>(std::lround(screenCursorY - fracY * static_cast<double>(newH)));
                    if (work.width > 0 && work.height > 0) {
                        newX = std::clamp(newX, work.x, std::max(work.x, work.x + work.width - newW));
                        newY = std::clamp(newY, work.y, std::max(work.y, work.y + work.height - newH));
                    }
                    zoomLevel = 1.0;
                    panPxX = 0.0;
                    panPxY = 0.0;
                    panningImage = false;
                    swapToStandby({newX, newY, newW, newH}, std::nullopt);
                    return;
                }
                if (remainingFactor < 1.0) {
                    return;
                }
            }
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
    hudPinned = !hudPinned;
    const bool savedHud = hudPinned;
    updateFolderSettings([savedHud](AppSettings& s) { s.hudPinned = savedHud; });
    needsRender = true;
}

void ExplorerWindow::updateHudOverlay(const int vpW, const int vpH) {
    if (hudMaterialInstance == nullptr || engine == nullptr || scene == nullptr || vpW <= 0 || vpH <= 0) {
        return;
    }
    std::string text;
    float opacity = 0.0f;

    if (hudPinned) {
        text = buildPinnedHudText();
        opacity = 1.0f;
    } else if (isSelectedThumbRendering()) {
        text = "Rendering thumbnail...";
        opacity = 0.92f;
    }

    if (text.empty() || opacity <= 0.005f) {
        hudMesh.hide(scene);
        lastRenderedHudText.clear();
        lastHudOpacity = -1.0f;
        return;
    }

    if (text != lastRenderedHudText || vpW != lastHudVpW || vpH != lastHudVpH) {
        const int pillH = 34;
        const int estW = static_cast<int>(text.size()) * 9 + 36;
        const int maxHi = std::min(760, std::max(80, vpW - 24));
        const int pillW = std::clamp(estW, std::min(120, maxHi), maxHi);

        filament::Texture* oldTex = nullptr;
        if (hudTexture == nullptr || text != lastRenderedHudText || pillW != lastHudPillW) {
            std::vector<uint8_t> rgba(static_cast<size_t>(pillW) * static_cast<size_t>(pillH) * 4u, 0);
            const float radius = 10.0f;
            for (int y = 0; y < pillH; y++) {
                for (int x = 0; x < pillW; x++) {
                    const float px = static_cast<float>(x) + 0.5f;
                    const float py = static_cast<float>(y) + 0.5f;
                    const float rx = std::max(0.0f, std::abs(px - static_cast<float>(pillW) * 0.5f) - (static_cast<float>(pillW) * 0.5f - radius));
                    const float ry = std::max(0.0f, std::abs(py - static_cast<float>(pillH) * 0.5f) - (static_cast<float>(pillH) * 0.5f - radius));
                    const float dist = std::sqrt(rx * rx + ry * ry) - radius;
                    if (dist >= 0.75f) continue;
                    const float cov = std::clamp(0.75f - dist, 0.0f, 1.0f);
                    const bool isBorder = (dist > -1.35f);
                    const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(pillW) + static_cast<size_t>(x)) * 4u;
                    rgba[o + 0] = isBorder ? 86 : 16;
                    rgba[o + 1] = isBorder ? 92 : 18;
                    rgba[o + 2] = isBorder ? 104 : 22;
                    rgba[o + 3] = static_cast<uint8_t>(std::lround((isBorder ? 235.0f : 212.0f) * cov));
                }
            }
            platform::drawCenteredTextOnRgba(
                    rgba.data(), pillW, pillH,
                    12, 0, pillW - 12, pillH,
                    text, 15, false, 240, 244, 248, false);

            oldTex = hudTexture;
            hudTexture = filament::Texture::Builder()
                    .width(static_cast<uint32_t>(pillW))
                    .height(static_cast<uint32_t>(pillH))
                    .levels(1)
                    .sampler(filament::Texture::Sampler::SAMPLER_2D)
                    .format(filament::Texture::InternalFormat::RGBA8)
                    .build(*engine);
            hudTexture->setImage(*engine, 0,
                    pixelBufferFromVector(std::move(rgba),
                            filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));

            filament::TextureSampler sampler(
                    filament::TextureSampler::MinFilter::LINEAR,
                    filament::TextureSampler::MagFilter::LINEAR,
                    filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
            hudMaterialInstance->setParameter("overlay", hudTexture, sampler);
            lastHudPillW = pillW;
        }

        const float marginBottom = 16.0f;
        const float x0 = (static_cast<float>(vpW) - static_cast<float>(pillW)) * 0.5f;
        const float x1 = x0 + static_cast<float>(pillW);
        const float y1 = static_cast<float>(vpH) - marginBottom;
        const float y0 = std::max(4.0f, y1 - static_cast<float>(pillH));

        const float ndcX0 = (x0 / static_cast<float>(vpW)) * 2.0f - 1.0f;
        const float ndcX1 = (x1 / static_cast<float>(vpW)) * 2.0f - 1.0f;
        const float ndcY0 = 1.0f - (y0 / static_cast<float>(vpH)) * 2.0f;
        const float ndcY1 = 1.0f - (y1 / static_cast<float>(vpH)) * 2.0f;

        std::vector<QuadVertex> verts = {
                {ndcX0, ndcY0, 0.0f, 0.0f, 0.0f},
                {ndcX1, ndcY0, 0.0f, 1.0f, 0.0f},
                {ndcX1, ndcY1, 0.0f, 1.0f, 1.0f},
                {ndcX0, ndcY1, 0.0f, 0.0f, 1.0f},
        };
        std::vector<uint16_t> idxs = {0, 1, 2, 0, 2, 3};

        hudMesh.upload(engine, scene, hudMaterialInstance,
                std::move(verts), std::move(idxs),
                configureQuadVertex,
                /*priority=*/7, /*cull=*/false,
                /*minVertexCapacity=*/4, /*minIndexCapacity=*/6);
        if (oldTex != nullptr) {
            engine->flushAndWait();
            engine->destroy(oldTex);
        }
        lastRenderedHudText = text;
        lastHudVpW = vpW;
        lastHudVpH = vpH;
    }

    if (std::abs(opacity - lastHudOpacity) > 0.005f) {
        hudMaterialInstance->setParameter("opacity", opacity);
        lastHudOpacity = opacity;
    }
}

void ExplorerWindow::applyExplorerRoundedCorners() {
    const bool wantRound = thumbnailMode && !explorerMaximized;
    windowHost.setRoundedCorners(0, wantRound);
    windowHost.setRoundedCorners(1, wantRound);
}

void ExplorerWindow::applyBackgroundClearColors() {
    const bool pureBlack = !thumbnailMode && !showingEmptyMessage && blackBackground;
    if (materialInstance != nullptr) {
        materialInstance->setParameter("background",
                pureBlack ? float3{0.0f, 0.0f, 0.0f} : float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
    }
    if (thumbMaterialInstance != nullptr) {
        auto srgbToLinearExact = [](const float s) -> float {
            return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
        };
        const float cr = srgbToLinearExact(explorerTheme.contentBg.rf());
        const float cg = srgbToLinearExact(explorerTheme.contentBg.gf());
        const float cb = srgbToLinearExact(explorerTheme.contentBg.bf());
        thumbMaterialInstance->setParameter("background", float3{cr, cg, cb});
    }
    thumbCache.setBackdropRgb(explorerTheme.contentBg.r, explorerTheme.contentBg.g, explorerTheme.contentBg.b);

    filament::Renderer::ClearOptions clear;
    if (thumbnailMode) {
        clear.clearColor = {
            explorerTheme.contentBg.rf(),
            explorerTheme.contentBg.gf(),
            explorerTheme.contentBg.bf(),
            1.0f
        };
    } else {
        clear.clearColor = pureBlack
                ? filament::math::float4{0.0f, 0.0f, 0.0f, 1.0f}
                : filament::math::float4{CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f};
    }
    clear.clear = true;
    for (WindowSlot& slot : slots) {
        if (slot.renderer != nullptr) {
            slot.renderer->setClearOptions(clear);
        }
    }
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

void ExplorerWindow::setSceneMode(const bool showThumbnails) {
    if (showThumbnails) {
        if (quadInScene && scene != nullptr) {
            scene->remove(quadEntity);
            quadInScene = false;
        }
        thumbGridMesh.show(scene);
        uiMesh.show(scene);
    } else {
        thumbGridMesh.hide(scene);
        uiMesh.hide(scene);
        if (hasActiveToast() || modalActive || contextMenu.isOpen()) {
            uiDirty = true;
        }
        if ((hasLoadedImage || showingEmptyMessage) && !quadInScene) {
            scene->addEntity(quadEntity);
            quadInScene = true;
        }
    }
    applyExplorerRoundedCorners();
}

void ExplorerWindow::rebuildStarOverlayMesh(const int fbWidth, const int fbHeight) {
    if (starMaterialInstance == nullptr || engine == nullptr || scene == nullptr) {
        starDirty = false;
        return;
    }

    std::vector<QuadVertex> vertices;
    std::vector<uint32_t> indices;

    const auto appendStar = [&](const float x0, const float y0, const float x1, const float y1,
                                const float vpW, const float vpH) {
        const float ndcX0 = (x0 / vpW) * 2.0f - 1.0f;
        const float ndcX1 = (x1 / vpW) * 2.0f - 1.0f;
        const float ndcY0 = 1.0f - (y0 / vpH) * 2.0f;
        const float ndcY1 = 1.0f - (y1 / vpH) * 2.0f;

        const auto base = static_cast<uint32_t>(vertices.size());
        // UV0 spans [-1, 1]^2 with +Y up so sdStar5 points upright.
        vertices.push_back({ndcX0, ndcY0, 0.0f, -1.0f,  1.0f});
        vertices.push_back({ndcX1, ndcY0, 0.0f,  1.0f,  1.0f});
        vertices.push_back({ndcX1, ndcY1, 0.0f,  1.0f, -1.0f});
        vertices.push_back({ndcX0, ndcY1, 0.0f, -1.0f, -1.0f});
        indices.push_back(base + 0);
        indices.push_back(base + 1);
        indices.push_back(base + 2);
        indices.push_back(base + 0);
        indices.push_back(base + 2);
        indices.push_back(base + 3);
    };

    if (thumbnailMode) {
        if (!thumbFiles.empty() && !favorites.empty() && fbWidth > 0 && fbHeight > 0) {
            const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
            const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
            int firstRow = 0, lastRow = -1;
            m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
            const float starSize = std::clamp(static_cast<float>(thumbLayout.cellSize) * 0.14f, 18.0f, 30.0f);
            const float margin = 6.0f;
            const float vpW = static_cast<float>(m.fbWidth);
            const float vpH = static_cast<float>(m.fbHeight);
            const float gridTop = static_cast<float>(m.gridY);
            const float gridBot = static_cast<float>(m.gridY + m.gridH);

            for (int row = firstRow; row <= lastRow; row++) {
                size_t rowStart = 0, rowEnd = 0;
                m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
                for (size_t idx = rowStart; idx < rowEnd; idx++) {
                    if (isThumbDirectory(idx)) continue;
                    if (!favorites.contains(thumbFiles[idx])) continue;
                    const ThumbTileBox box = m.tileAt(idx, thumbLayout.cellSize, pad);
                    const float cellY = static_cast<float>(m.gridY) + box.y - static_cast<float>(thumbScrollY);
                    const float x1 = box.x + box.w - margin;
                    const float x0 = x1 - starSize;
                    const float y0 = cellY + margin;
                    const float y1 = y0 + starSize;
                    if (y0 < gridTop || y1 > gridBot) continue;
                    appendStar(x0, y0, x1, y1, vpW, vpH);
                }
            }
        }
    } else if (!showingEmptyMessage && hasLoadedImage && !currentFilePath.empty() &&
               favorites.contains(currentFilePath) && fbWidth > 0 && fbHeight > 0) {
        float vpW = static_cast<float>(fbWidth);
        float vpH = static_cast<float>(fbHeight);
        float imgW = vpW;
        float imgH = vpH;
        float imgRight = vpW;
        float imgTop = 0.0f;

        if (useMonitorBackdropWindow()) {
            int vl = 0, vt = 0, vw = fbWidth, vh = fbHeight;
            activeImageViewportSize(fbWidth, fbHeight, vl, vt, vw, vh);
            vpW = static_cast<float>(std::max(1, vw));
            vpH = static_cast<float>(std::max(1, vh));
            imgW = vpW;
            imgH = vpH;
            imgRight = vpW;
            imgTop = 0.0f;
        } else if (effectiveImageWidth() > 0 && effectiveImageHeight() > 0) {
            const double windowAspect = static_cast<double>(fbWidth) / static_cast<double>(fbHeight);
            const double imageAspect = static_cast<double>(effectiveImageWidth()) / static_cast<double>(effectiveImageHeight());
            float scaleX = 1.0f;
            float scaleY = 1.0f;
            if (windowAspect > imageAspect) {
                scaleX = static_cast<float>(imageAspect / windowAspect);
            } else if (windowAspect < imageAspect) {
                scaleY = static_cast<float>(windowAspect / imageAspect);
            }
            imgW = vpW * scaleX;
            imgH = vpH * scaleY;
            imgRight = (vpW + imgW) * 0.5f;
            imgTop = (vpH - imgH) * 0.5f;
        }

        const float starSize = std::clamp(std::min(imgW, imgH) * 0.07f, 20.0f, 40.0f);
        const float margin = std::clamp(starSize * 0.30f, 6.0f, 14.0f);
        const float x1 = imgRight - margin;
        const float x0 = x1 - starSize;
        const float y0 = imgTop + margin;
        const float y1 = y0 + starSize;
        appendStar(x0, y0, x1, y1, vpW, vpH);
    }

    starMesh.upload(engine, scene, starMaterialInstance,
            std::move(vertices), std::move(indices),
            configureQuadVertex,
            /*priority=*/5, /*cull=*/false,
            /*minVertexCapacity=*/16, /*minIndexCapacity=*/24);

    starDirty = false;
}

void ExplorerWindow::updateSlotLayout(WindowSlot& slot, const int explicitWidth, const int explicitHeight) {
    if (slot.window == nullptr || slot.view == nullptr) return;
    int fbWidth = explicitWidth;
    int fbHeight = explicitHeight;
    if (fbWidth <= 0 || fbHeight <= 0) {
        windowHost.getClientSize(slot.index, fbWidth, fbHeight);
        if (fbWidth <= 0 || fbHeight <= 0) {
            glfwGetFramebufferSize(slot.window, &fbWidth, &fbHeight);
        }
    }
    if (fbWidth <= 0 || fbHeight <= 0) return;

    slot.viewportWidth = fbWidth;
    slot.viewportHeight = fbHeight;

    if (thumbnailMode) {
        slot.view->setViewport({0, 0, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)});
        prepareExplorerStateAndRegions(fbWidth, fbHeight);
        scheduleVisibleThumbnails(fbWidth, fbHeight);
        rebuildThumbGridMesh(fbWidth, fbHeight);
        rebuildStarOverlayMesh(fbWidth, fbHeight);
        rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
        return;
    }

    if (useMonitorBackdropWindow()) {
        int vpLeft = 0, vpTop = 0, vpW = fbWidth, vpH = fbHeight;
        activeImageViewportSize(fbWidth, fbHeight, vpLeft, vpTop, vpW, vpH);
        const int vpBottom = std::max(0, fbHeight - (vpTop + vpH));
        slot.view->setViewport({vpLeft, vpBottom,
                static_cast<uint32_t>(vpW), static_cast<uint32_t>(vpH)});
        applyImageQuadTransform(vpW, vpH);
        rebuildStarOverlayMesh(fbWidth, fbHeight);
        return;
    }

    slot.view->setViewport({0, 0, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)});
    applyImageQuadTransform(fbWidth, fbHeight);
    rebuildStarOverlayMesh(fbWidth, fbHeight);
}

bool ExplorerWindow::renderSlot(WindowSlot& slot, const bool waitForPresent, const bool revealIfFirst) {
    if (slot.window == nullptr || engine == nullptr || slot.renderer == nullptr) {
        return false;
    }
    if (glfwGetWindowAttrib(slot.window, GLFW_ICONIFIED) == GLFW_TRUE) return false;

    int fbWidth = 0;
    int fbHeight = 0;
    windowHost.getClientSize(slot.index, fbWidth, fbHeight);
    if (fbWidth <= 0 || fbHeight <= 0) return false;

    // Proactively recreate the Vulkan SwapChain BEFORE rendering whenever the HWND size changed.
    // Without this, Filament renders the first frame at the new viewport into the old swapchain size
    // (shifting vertically by oldH - newH and stretching), then rebuilds on VK_SUBOPTIMAL_KHR
    // and visibly jumps on the following frame.
    const bool swapChainResized =
            (slot.swapChain == nullptr || fbWidth != slot.swapChainWidth || fbHeight != slot.swapChainHeight);
    if (swapChainResized) {
        if (slot.swapChain != nullptr) {
            engine->flushAndWait();
            engine->destroy(slot.swapChain);
            slot.swapChain = nullptr;
        }
        slot.swapChain = engine->createSwapChain(windowHost.nativeSwapChainHandle(slot.window));
        if (slot.swapChain == nullptr) return false;
        slot.swapChainWidth = fbWidth;
        slot.swapChainHeight = fbHeight;
    }

    if (uiMesh.visibleInScene && shared != nullptr) {
        const int curDpiKey = SharedRuntime::quantizeUiDpi(currentDpiScale());
        if (curDpiKey != boundUiFontDpiKey) {
            uiDirty = true;
        } else if (const auto it = shared->uiFontsByDpi.find(curDpiKey); it != shared->uiFontsByDpi.end()) {
            if (it->second.texture != boundUiFontTexture || it->second.uploadedGen != boundUiFontGen) {
                uiDirty = true;
            }
        }
    }

    if (fbWidth != slot.viewportWidth || fbHeight != slot.viewportHeight) {
        updateSlotLayout(slot, fbWidth, fbHeight);
        if (!thumbnailMode && (modalActive || hasActiveToast() || contextMenu.isOpen() || uiMesh.visibleInScene)) {
            rebuildExplorerUiMesh(fbWidth, fbHeight);
        }
    } else {
        if (thumbnailMode && (thumbGridDirty || thumbQueueDirty || uiDirty)) {
            prepareExplorerStateAndRegions(fbWidth, fbHeight);
            if (thumbQueueDirty) scheduleVisibleThumbnails(fbWidth, fbHeight);
            if (thumbGridDirty) rebuildThumbGridMesh(fbWidth, fbHeight);
            if (uiDirty) rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
        } else if (!thumbnailMode && (modalActive || hasActiveToast() || contextMenu.isOpen() || uiMesh.visibleInScene) && uiDirty) {
            rebuildExplorerUiMesh(fbWidth, fbHeight);
        }
        if (starDirty) {
            rebuildStarOverlayMesh(fbWidth, fbHeight);
        }
    }

    int hudVpW = fbWidth;
    int hudVpH = fbHeight;
    if (!thumbnailMode && useMonitorBackdropWindow()) {
        int vl = 0, vt = 0;
        activeImageViewportSize(fbWidth, fbHeight, vl, vt, hudVpW, hudVpH);
    }
    updateHudOverlay(hudVpW, hudVpH);

    bool presented = false;
    const bool mustPresent = waitForPresent || swapChainResized;
    const int maxAttempts = mustPresent ? 2 : 1;
    for (int attempt = 0; attempt < maxAttempts; attempt++) {
        if (slot.renderer->beginFrame(slot.swapChain)) {
            slot.renderer->render(slot.view);
            slot.renderer->endFrame();
            presented = true;
            break;
        }
        if (mustPresent) {
            engine->flushAndWait();
        }
    }
    if (!presented) {
        needsRender = true;
        return false;
    }
    needsRender = false;
    lastPresentedWidth = fbWidth;
    lastPresentedHeight = fbHeight;
    resizePendingPresent = false;

    bool flushed = false;
    if (mustPresent || (revealIfFirst && !shown)) {
        engine->flushAndWait();
        flushed = true;
    }
    if (revealIfFirst && !shown) {
        windowHost.revealFirstWindow(slot.index);
        shown = true;
    }
    return flushed;
}

bool ExplorerWindow::swapToStandby(const WindowRect& targetRect, const std::optional<PixelRect>& targetClip) {
    WindowSlot& front = active();
    WindowSlot& back = standby();

    windowHost.moveAndResizeSlot(back.index, targetRect, /*isHidden=*/true, suppressResizeRender);
    if (targetClip.has_value()) {
        windowHost.applyClipRegion(back.index, *targetClip, false);
    } else {
        windowHost.clearClipRegion(back.index, false);
    }
    updateSlotLayout(back, targetRect.width, targetRect.height);
    if (!thumbnailMode && (toastActive || modalActive || contextMenu.isOpen())) {
        uiDirty = true;
    }
    bool flushed = renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false);

    windowHost.swapVisibleSlots(front.index, back.index);
    activeSlot = 1 - activeSlot;
    // Present once more directly into the now-visible HWND so Windows DWM unconditionally
    // latches the Vulkan swapchain surface (presents while WS_VISIBLE==0 can be ignored by DWM).
    if (renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false)) {
        flushed = true;
    }
    return flushed;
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
    activeAnimation = std::move(decoded.animation);
    animFrameIndex = 0;
    animPaused = false;
    if (activeAnimation.has_value() && activeAnimation->isAnimated()) {
        const int delayMs = std::clamp(activeAnimation->frames[0].delayMs, 16, 10000);
        nextAnimFrameTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
    }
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
    if (activeAnimation.has_value() && activeAnimation->isAnimated()) {
        loadMsg += ", animated " + std::to_string(activeAnimation->frames.size()) + " frames";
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
    slideshowActive = false;
    slideshowOrder.clear();
    slideshowPos = 0;
    activeAnimation.reset();
    animFrameIndex = 0;
    animPaused = false;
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

void ExplorerWindow::destroy() {
    if (destroyed) return;
    destroyed = true;
    log("Shutdown started");
    stopVideoPreview();
    if (activeProgressTask) {
        activeProgressTask->requestCancel();
        activeProgressTask.reset();
    }
    transferInProgress = false;
    contextMenu.close();
    modalActive = false;
    modalValidator = nullptr;
    modalOnComplete = nullptr;
    cancelAsyncFilterJob();
    windowHost.closeMetadataWindow(-1);
    // Hide the viewer immediately so quitting feels instant and never triggers "Not Responding"
    // while background thumbnail/prefetch workers finish any in-flight decode.
    windowHost.hideAllSlots();
    // Signal all background workers to stop in parallel before joining any of them.
    folderWatcher.requestStop();
    folderIndex.requestStop();
    prefetcher.requestStop();
    thumbCache.requestStop();
    if (shared != nullptr) shared->mediaArt.cancelWindow(windowId);
    folderWatcher.stop();
    folderIndex.stop();
    prefetcher.stop();
    thumbCache.stop();
    if (engine != nullptr) {
        engine->flushAndWait();
        uiMesh.destroy(engine, scene);
        if (uiMaterialInstance != nullptr) {
            engine->destroy(uiMaterialInstance);
            uiMaterialInstance = nullptr;
        }
        boundUiFontDpiKey = 0;
        boundUiFontTexture = nullptr;
        boundUiFontGen = 0;
        hudMesh.destroy(engine, scene);
        if (hudTexture != nullptr) {
            engine->destroy(hudTexture);
            hudTexture = nullptr;
        }
        if (hudMaterialInstance != nullptr) {
            engine->destroy(hudMaterialInstance);
            hudMaterialInstance = nullptr;
        }
        starMesh.destroy(engine, scene);
        if (starMaterialInstance != nullptr) {
            engine->destroy(starMaterialInstance);
            starMaterialInstance = nullptr;
        }
        thumbGridMesh.destroy(engine, scene);
        if (thumbArrayTexture != nullptr) {
            engine->destroy(thumbArrayTexture);
            thumbArrayTexture = nullptr;
        }
        if (thumbMaterialInstance != nullptr) {
            engine->destroy(thumbMaterialInstance);
            thumbMaterialInstance = nullptr;
        }
        if (quadInScene && scene != nullptr) {
            scene->remove(quadEntity);
            quadInScene = false;
        }
        if (quadEntity) {
            engine->destroy(quadEntity);
            utils::EntityManager::get().destroy(quadEntity);
            quadEntity = {};
        }
        if (imageTexture != nullptr) {
            engine->destroy(imageTexture);
            imageTexture = nullptr;
        }
        if (materialInstance != nullptr) {
            engine->destroy(materialInstance);
            materialInstance = nullptr;
        }
        if (vertexBuffer != nullptr) {
            engine->destroy(vertexBuffer);
            vertexBuffer = nullptr;
        }
        if (indexBuffer != nullptr) {
            engine->destroy(indexBuffer);
            indexBuffer = nullptr;
        }
        for (WindowSlot& slot : slots) {
            if (slot.view != nullptr) {
                engine->destroy(slot.view);
                slot.view = nullptr;
            }
            if (slot.renderer != nullptr) {
                engine->destroy(slot.renderer);
                slot.renderer = nullptr;
            }
            if (slot.swapChain != nullptr) {
                engine->destroy(slot.swapChain);
                slot.swapChain = nullptr;
            }
        }
        if (cameraEntity) {
            engine->destroyCameraComponent(cameraEntity);
            utils::EntityManager::get().destroy(cameraEntity);
            cameraEntity = {};
            camera = nullptr;
        }
        if (scene != nullptr) {
            engine->destroy(scene);
            scene = nullptr;
        }
        engine = nullptr;
    }
    for (WindowSlot& slot : slots) {
        if (slot.window != nullptr) {
            glfwDestroyWindow(slot.window);
            slot.window = nullptr;
        }
    }
    windowHost.detachAndDestroy();
    log("Window closed cleanly");
}
