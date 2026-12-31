#include "view_mode/image_view_mode.hpp"
#include "explorer_window.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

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
            } else if (app.slideshow.isActive()) {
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
    if (app.animPlayer.isAnimated()) {
        label += app.animPlayer.isPaused() ? "  [Paused]" : "  [Anim]";
    }
    if (app.slideshow.isActive()) label += "  [Slideshow]";
    return label;
}
