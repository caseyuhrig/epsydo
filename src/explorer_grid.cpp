#include "explorer_window.h"
#include "progress_task.h"
#include "settings.h"

#include <filament/Engine.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/Scene.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>
#include <math/vec3.h>

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using filament::math::float3;

// =============================================================================
// Polymorphic view mode: ExplorerViewMode
// =============================================================================

void ExplorerViewMode::onTick(ExplorerWindow& app) {
    app.handleThumbNavigation();
    if (app.pollAndUploadCompletedThumbs()) {
        app.thumbGridDirty = true;
        app.needsRender = true;
    }
    app.tickVideoPreview();
}

void ExplorerViewMode::onExternalFolderChange(ExplorerWindow& app) {
    if (app.transferInProgress) return;
    const std::filesystem::path watchedDir = app.activeFolderPath();
    if (watchedDir.empty()) return;

    // If the currently viewed folder itself was deleted/moved externally while in Explorer View,
    // step cleanly up to the nearest existing parent directory instead of stranding the window.
    std::error_code dirEc;
    if (!std::filesystem::is_directory(watchedDir, dirEc) || dirEc) {
        std::filesystem::path fallback = watchedDir.parent_path();
        while (!fallback.empty()) {
            std::error_code pEc;
            if (std::filesystem::is_directory(fallback, pEc) && !pEc) break;
            const std::filesystem::path nextParent = fallback.parent_path();
            if (nextParent == fallback) {
                fallback.clear();
                break;
            }
            fallback = nextParent;
        }
        if (fallback.empty()) fallback = platform::userHomeDir();
        log("Watched folder removed externally (" + utf8FromPath(watchedDir)
                + "); navigating up to " + utf8FromPath(fallback));
        app.navigateThumbnailDirectory(fallback, std::nullopt, /*recordHistory=*/false);
        return;
    }

    const std::filesystem::path prevItemPath = app.focusedThumbPath();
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

    // Invalidate GPU thumbnails & cached metadata for files whose contents changed on disk
    // (e.g. overwritten in place by an external editor or generator) and retry previously failed files.
    bool anySlotInvalidated = !app.thumbFailedIndices.empty();
    app.thumbFailedIndices.clear();
    for (auto it = app.thumbFileToSlot.begin(); it != app.thumbFileToSlot.end(); ) {
        const size_t fileIdx = it->first;
        const uint32_t slotIdx = it->second;
        ThumbGpuSlot& gs = app.thumbGpuSlots[slotIdx];
        if (fileIdx < app.thumbFiles.size() && !app.isThumbDirectory(fileIdx) && gs.fileStamp.valid) {
            const file_utils::FileStamp curStamp = file_utils::readFileStamp(app.thumbFiles[fileIdx]);
            if (!curStamp.valid || curStamp != gs.fileStamp) {
                if (app.shared != nullptr && !gs.pathKey.empty()) {
                    app.shared->aspectRatioCache.erase(gs.pathKey);
                    app.shared->colorMaskCache.erase(gs.pathKey);
                }
                gs.occupied = false;
                gs.packedQuadrant = false;
                gs.fromMediaArt = false;
                gs.isMoviePoster = false;
                gs.fileStamp = {};
                gs.pathKey.clear();
                it = app.thumbFileToSlot.erase(it);
                anySlotInvalidated = true;
                continue;
            }
        }
        ++it;
    }
    app.prefetcher.invalidateAll();

    // In Explorer / Thumbnail View, always stay inside Explorer View even when a folder becomes empty.
    const std::optional<std::filesystem::path> thumbFocus =
            prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
    app.syncThumbFilesFromFolderIndex(thumbFocus, app.thumbSelected);
    if (anySlotInvalidated) {
        // Ensure invalidated or newly writable files are re-scheduled even when the filename list is unchanged.
        app.thumbFolderGen++;
        for (auto& gs : app.thumbGpuSlots) {
            if (gs.occupied) gs.folderGeneration = app.thumbFolderGen;
        }
        app.thumbCache.setFolder(app.thumbFolderGen, app.thumbFiles);
        app.scheduleMediaArtForCurrentFolder();
        app.cachedGalleryValid = false;
    }
    app.ensureSelectedThumbVisible(app.active().viewportWidth, app.active().viewportHeight);
    app.thumbQueueDirty = true;
    app.thumbGridDirty = true;
    app.starDirty = true;
    app.uiDirty = true;
    app.needsRender = true;
}

void ExplorerViewMode::onDisplayChanged(ExplorerWindow& app) {
    if (app.activeWindow() == nullptr) return;
    const MonitorBounds monitor = monitorForWindow(app.activeWindow());
    log("Display configuration changed: active monitor " + std::to_string(monitor.width)
            + "x" + std::to_string(monitor.height)
            + " at (" + std::to_string(monitor.x) + "," + std::to_string(monitor.y) + ")");

    const platform::Rect work = app.windowHost.monitorWorkAreaForSlot(app.activeSlot);
    const int workX = (work.width > 0 && work.height > 0) ? work.x : monitor.x;
    const int workY = (work.width > 0 && work.height > 0) ? work.y : monitor.y;
    const int workW = std::max(MIN_WINDOW_SIZE, (work.width > 0 && work.height > 0) ? work.width : monitor.width);
    const int workH = std::max(MIN_WINDOW_SIZE, (work.width > 0 && work.height > 0) ? work.height : monitor.height);
    WindowRect targetRect{};
    if (app.explorerMaximized) {
        targetRect = WindowRect{workX, workY, workW, workH};
    } else if (app.explorerChromeVisible) {
        const WindowRect cur = app.currentWindowRect();
        const WindowRect fallback = ExplorerWindow::defaultExplorerWindowRect(monitor);
        const int w = std::clamp(cur.width > 0 ? cur.width : fallback.width, MIN_WINDOW_SIZE, workW);
        const int h = std::clamp(cur.height > 0 ? cur.height : fallback.height, MIN_WINDOW_SIZE, workH);
        const int x = std::clamp(cur.x, workX, std::max(workX, workX + workW - w));
        const int y = std::clamp(cur.y, workY, std::max(workY, workY + workH - h));
        targetRect = WindowRect{x, y, w, h};
    } else {
        targetRect = centeredThumbWindowRect(app.thumbFiles.size(), monitor, app.thumbLayout);
    }
    app.ensureSelectedThumbVisible(targetRect.width, targetRect.height);
    app.thumbQueueDirty = true;
    app.thumbGridDirty = true;
    app.uiDirty = true;
    app.swapToStandby(targetRect, std::nullopt);
}

void ExplorerViewMode::onDeleteAction(ExplorerWindow& app) {
    app.confirmAndDelete(app.thumbSelection.inOrder(app.thumbFiles));
}

void ExplorerViewMode::onScroll(ExplorerWindow& app, double, const double yoffset) {
    GLFWwindow* window = app.activeWindow();
    const bool ctrlHeld = platform::isControlKeyDown() ||
            glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
            glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS;
    if (ctrlHeld) {
        app.pendingThumbScrollDelta = 0.0;
        app.enqueueCommand(WindowCommand::withDelta(
                WindowCommandKind::AdjustThumbSize, (yoffset > 0.0) ? 24 : -24));
        return;
    }
    if (app.videoPreviewActive && app.videoPreviewIsAudio && app.hoverPreviewStream && app.shared != nullptr) {
        const int step = (yoffset > 0.0) ? 5 : -5;
        const int nextVol = std::clamp(app.shared->audioHoverVolume + step, 0, 100);
        app.shared->setAudioHoverVolume(nextVol);
        app.hoverPreviewStream->setVolume(static_cast<float>(nextVol) / 100.0f);
        const std::string volMsg = (nextVol == 0)
                ? "Muted (0%)"
                : (std::to_string(nextVol) + "%");
        app.showToast("Audio Volume", volMsg, ModalTone::Info, 1100, /*playChime=*/false);
        return;
    }
    double cx = 0.0, cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    if (app.explorerChromeVisible &&
        app.explorerRegions.navPane.valid() &&
        app.explorerRegions.navPane.contains(static_cast<float>(cx), static_cast<float>(cy))) {
        const float step = std::max(28.0f, app.explorerRegions.navRowHeight * 2.5f);
        const float next = std::clamp(
                app.navScrollY - static_cast<float>(yoffset) * step,
                0.0f, app.explorerRegions.navMaxScrollY);
        if (std::abs(next - app.navScrollY) > 0.25f) {
            app.navScrollY = next;
            app.uiDirty = true;
            app.needsRender = true;
        }
        return;
    }
    const int step = std::max(1, app.thumbLayout.cellSize + app.thumbLayout.thumbGap);
    app.pendingThumbScrollDelta -= yoffset * static_cast<double>(step) * 0.5;
}

void ExplorerViewMode::onKey(ExplorerWindow& app, const int key, int, const int action, const int mods) {
    const bool noMods = (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    const bool ctrlOnly = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;

    // Live instant search box editing in Explorer View.
    if (app.searchFocused) {
        if (action != GLFW_PRESS && action != GLFW_REPEAT) return;
        const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
        if (action == GLFW_PRESS && key == GLFW_KEY_ESCAPE) {
            app.searchInput.text.clear();
            app.searchInput.caretByte = 0;
            app.searchInput.selAnchorByte = 0;
            app.searchFocused = false;
            app.searchDragSelecting = false;
            app.applyActiveFiltersAndRefresh(true);
            return;
        }
        if (action == GLFW_PRESS && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)) {
            app.searchFocused = false;
            app.searchDragSelecting = false;
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (action == GLFW_PRESS && ctrlOnly && key == GLFW_KEY_F) {
            app.searchInput.selectAll();
            app.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_A) {
            app.searchInput.selectAll();
            app.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_C) {
            if (app.searchInput.hasSelection()) {
                platform::copyTextToClipboard(app.activeWindow(), app.searchInput.selectedText());
            }
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_X) {
            if (app.searchInput.hasSelection()) {
                platform::copyTextToClipboard(app.activeWindow(), app.searchInput.selectedText());
                if (app.searchInput.deleteSelection()) {
                    app.searchCaretEpoch = std::chrono::steady_clock::now();
                    app.applyActiveFiltersAndRefresh(true);
                }
            }
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_V) {
            if (const char* clip = glfwGetClipboardString(app.activeWindow()); clip != nullptr && *clip != '\0') {
                std::string clean;
                for (const char* p = clip; *p != '\0'; ++p) {
                    if (*p == '\r' || *p == '\n') break;
                    clean.push_back(*p);
                }
                if (app.searchInput.insertUtf8(clean)) {
                    app.searchCaretEpoch = std::chrono::steady_clock::now();
                    app.applyActiveFiltersAndRefresh(true);
                }
            }
            return;
        }
        if (key == GLFW_KEY_BACKSPACE) {
            if (app.searchInput.backspace()) {
                app.searchCaretEpoch = std::chrono::steady_clock::now();
                app.applyActiveFiltersAndRefresh(true);
            }
            return;
        }
        if (key == GLFW_KEY_DELETE) {
            if (app.searchInput.deleteForward()) {
                app.searchCaretEpoch = std::chrono::steady_clock::now();
                app.applyActiveFiltersAndRefresh(true);
            }
            return;
        }
        if (key == GLFW_KEY_LEFT) {
            app.searchInput.moveCaretLeft(shift);
            app.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (key == GLFW_KEY_RIGHT) {
            app.searchInput.moveCaretRight(shift);
            app.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (key == GLFW_KEY_HOME) {
            app.searchInput.moveCaretHome(shift);
            app.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (key == GLFW_KEY_END) {
            app.searchInput.moveCaretEnd(shift);
            app.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        return;
    }

    if (action == GLFW_PRESS) {
        if ((ctrlOnly && key == GLFW_KEY_F) ||
            (noMods && (mods & GLFW_MOD_SHIFT) == 0 && key == GLFW_KEY_SLASH)) {
            if (app.explorerChromeVisible) {
                app.closeDropdown();
                app.searchFocused = true;
                app.searchDragSelecting = false;
                app.ignoreNextSearchSlash = (key == GLFW_KEY_SLASH);
                app.searchInput.selectAll();
                app.searchCaretEpoch = std::chrono::steady_clock::now();
                app.uiDirty = true;
                app.needsRender = true;
                return;
            }
        }
    }

    if (app.handleSharedViewKey(key, action, mods)) return;

    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_F && noMods) {
            app.enqueueCommand(WindowCommandKind::ToggleFavoritesFilter);
            return;
        }
        if (key == GLFW_KEY_N && ctrlOnly) {
            app.openFolderInNewWindow(app.activeFolderPath());
            return;
        }
        if ((key == GLFW_KEY_N && noMods) || (key == GLFW_KEY_F9 && noMods)) {
            app.enqueueCommand(WindowCommandKind::ToggleExplorerChrome);
            return;
        }
        if (key == GLFW_KEY_C && noMods) {
            app.enqueueCommand(WindowCommandKind::ToggleCaptions);
            return;
        }
        if (key == GLFW_KEY_G && noMods) {
            app.enqueueCommand(WindowCommandKind::ToggleGalleryMode);
            return;
        }
        if (key == GLFW_KEY_A && ctrlOnly) {
            app.selectAllThumbnails();
            return;
        }
        if (key == GLFW_KEY_T && ctrlOnly) {
            app.enqueueCommand(WindowCommandKind::NewTab);
            return;
        }
        if (key == GLFW_KEY_W && ctrlOnly) {
            app.enqueueCommand(WindowCommandKind::CloseTab);
            return;
        }
        if (key == GLFW_KEY_TAB && (mods & GLFW_MOD_CONTROL) != 0) {
            app.enqueueCommand(WindowCommand::withDelta(
                    WindowCommandKind::CycleTab, ((mods & GLFW_MOD_SHIFT) != 0) ? -1 : 1));
            return;
        }
        if (key == GLFW_KEY_LEFT && (mods & GLFW_MOD_ALT) != 0) {
            app.enqueueCommand(WindowCommandKind::NavBack);
            return;
        }
        if (key == GLFW_KEY_RIGHT && (mods & GLFW_MOD_ALT) != 0) {
            app.enqueueCommand(WindowCommandKind::NavForward);
            return;
        }
        if (key == GLFW_KEY_F5 && noMods) {
            app.enqueueCommand(WindowCommandKind::RefreshFolder);
            return;
        }
        if (key == GLFW_KEY_ESCAPE) {
            if (app.openDropdown != ExplorerDropdownKind::None) {
                app.closeDropdown();
            } else if (app.thumbSelection.size() > 1) {
                app.selectThumbnailIndex(app.thumbSelected, false);
            } else if (app.explorerState.hasActiveFilter()) {
                app.clearAllFilters(true);
            } else if (app.tabDragging) {
                app.cancelTabDrag();
            } else if (app.windowHost.isMetadataWindowOpen()) {
                app.closeMetadataWindow();
            } else if (app.slideshowActive) {
                app.stopSlideshow(true);
            } else {
                app.closeRequested = true;
            }
            return;
        }
        if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
            app.enqueueCommand(WindowCommandKind::OpenSelectedThumb);
            return;
        }
    }

    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if (key == GLFW_KEY_EQUAL || key == GLFW_KEY_KP_ADD) {
            app.enqueueCommand(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, 24));
            return;
        }
        if (key == GLFW_KEY_MINUS || key == GLFW_KEY_KP_SUBTRACT) {
            app.enqueueCommand(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, -24));
            return;
        }
        app.pendingThumbExtend = (mods & GLFW_MOD_SHIFT) != 0;
        if (key == GLFW_KEY_RIGHT) app.pendingThumbMoveX += 1;
        else if (key == GLFW_KEY_LEFT) app.pendingThumbMoveX -= 1;
        else if (key == GLFW_KEY_DOWN) app.pendingThumbMoveY += 1;
        else if (key == GLFW_KEY_UP) app.pendingThumbMoveY -= 1;
        else if (key == GLFW_KEY_PAGE_DOWN) app.pendingThumbPage += 1;
        else if (key == GLFW_KEY_PAGE_UP) app.pendingThumbPage -= 1;
        else if (key == GLFW_KEY_HOME) app.pendingThumbHome = true;
        else if (key == GLFW_KEY_END) app.pendingThumbEnd = true;
    }
}

std::filesystem::path ExplorerViewMode::activeContextPath(const ExplorerWindow& app) const {
    const std::optional<size_t> idx = app.activeThumbIndex();
    return idx.has_value() ? app.thumbFiles[*idx] : std::filesystem::path{};
}

std::string ExplorerViewMode::buildPinnedHudText(ExplorerWindow& app) const {
    std::string label;
    if (!app.thumbFiles.empty()) {
        label = std::to_string(app.thumbSelected + 1) + " / " + std::to_string(app.thumbFiles.size());
        if (app.thumbSelection.size() > 1) {
            label += "  |  " + std::to_string(app.thumbSelection.size()) + " selected";
        } else if (app.thumbSelected < app.thumbFiles.size()) {
            label += "  |  " + utf8FromPath(app.thumbFiles[app.thumbSelected].filename());
        }
    } else {
        label = "Empty";
    }
    if (app.thumbFavoritesOnly) label += "  [Favorites]";
    if (app.isSelectedThumbRendering()) label += "  [Rendering...]";
    label += "  (" + std::to_string(app.thumbLayout.cellSize) + "px)";
    return label;
}

// =============================================================================
// ExplorerWindow explorer, thumbnail grid, tabs, filters, hover preview & modals
// =============================================================================

void ExplorerWindow::applyFolderSettings(const std::filesystem::path& dirPath) {
    const AppSettings s = SettingsStore::loadForFolder(dirPath);
    folderIndex.setSortOrder(
            s.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified,
            std::nullopt,
            s.sortAscending);
    thumbLayout.cellSize = std::clamp(s.thumbCellSize, 96, 512);
    viewSizeMode = (s.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
            : (s.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
    blackBackground = s.blackBackground;
    fullscreen = (viewSizeMode == ViewSizeMode::Fullscreen);
    if ((blackBackground || fullscreen) && activeWindow() != nullptr) {
        fullscreenMonitor = monitorForWindow(activeWindow());
    }
    slideshowIntervalMs = std::clamp(s.slideshowIntervalMs, 500, 60000);
    slideshowShuffle = s.slideshowShuffle;
    hudPinned = s.hudPinned;
    explorerChromeVisible = s.explorerChromeVisible;
    thumbCaptionsVisible = s.thumbCaptionsVisible;
    thumbGalleryMode = s.thumbGalleryMode;
    useMoviePosters = s.useMoviePosters;
    onlineMediaArt = s.onlineMediaArt;
    thumbCache.setUseMoviePosters(useMoviePosters);
    thumbCache.setOnlineMediaArt(onlineMediaArt);
    navPaneWidthDip = std::clamp(s.navPaneWidthDip, 140, 520);
    cachedGalleryValid = false;
    thumbGridDirty = true;
    starDirty = true;
    navRowsCacheDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::updateFolderSettings(const std::function<void(AppSettings&)>& mutator) const {
    if (!mutator) return;
    SettingsStore::updateForFolder(activeFolderPath(), mutator);
}

platform::ToastSoundKind ExplorerWindow::soundKindForTone(const ModalTone tone) {
    switch (tone) {
        case ModalTone::Positive: return platform::ToastSoundKind::Positive;
        case ModalTone::Warning: return platform::ToastSoundKind::Warning;
        case ModalTone::Danger: return platform::ToastSoundKind::Danger;
        case ModalTone::Custom: return platform::ToastSoundKind::Custom;
        case ModalTone::Info:
        default: return platform::ToastSoundKind::Info;
    }
}

void ExplorerWindow::showToast(
        const std::string& title,
        const std::string& message,
        const ModalTone tone,
        const int holdMs,
        const bool playChime) {
    if (title.empty() && message.empty()) return;
    const bool updateInPlace = toastActive && !playChime && toastTitle == title;
    toastTitle = title;
    toastMessage = message;
    toastTone = tone;
    toastActive = true;
    toastElapsedMs = updateInPlace ? std::min(toastElapsedMs, TOAST_FADE_IN_MS) : 0;
    toastHoldMs = std::max(500, holdMs);
    toastLastTick = std::chrono::steady_clock::now();
    toastHovered = false;
    toastCloseHovered = false;
    uiDirty = true;
    needsRender = true;
    if (playChime) {
        platform::playToastSound(soundKindForTone(tone));
    }
}

void ExplorerWindow::dismissToast() {
    if (!toastActive && toastTitle.empty() && toastMessage.empty()) return;
    toastActive = false;
    toastTitle.clear();
    toastMessage.clear();
    toastElapsedMs = 0;
    toastLayout = {};
    toastHovered = false;
    toastCloseHovered = false;
    uiDirty = true;
    needsRender = true;
}

bool ExplorerWindow::isToastAnimating() const {
    if (!hasActiveToast() || modalActive) return false;
    if (toastElapsedMs < TOAST_FADE_IN_MS) return true;
    if (!toastHovered && toastElapsedMs >= TOAST_FADE_IN_MS + toastHoldMs) return true;
    return false;
}

void ExplorerWindow::currentToastAnim(const float dpi, float& outOpacity, float& outYOffsetPx) const {
    outOpacity = 0.0f;
    outYOffsetPx = 0.0f;
    if (!hasActiveToast()) return;

    if (toastElapsedMs < TOAST_FADE_IN_MS) {
        const float t = std::clamp(
                static_cast<float>(toastElapsedMs) / static_cast<float>(TOAST_FADE_IN_MS), 0.0f, 1.0f);
        const float inv = 1.0f - t;
        const float eased = 1.0f - inv * inv * inv;  // Cubic ease-out rise
        outOpacity = std::max(0.02f, eased);
        outYOffsetPx = (1.0f - eased) * 24.0f * dpi;
        return;
    }

    const int64_t fadeOutStart = TOAST_FADE_IN_MS + toastHoldMs;
    if (toastElapsedMs < fadeOutStart) {
        outOpacity = 1.0f;
        outYOffsetPx = 0.0f;
        return;
    }

    const float t = std::clamp(
            static_cast<float>(toastElapsedMs - fadeOutStart) / static_cast<float>(TOAST_FADE_OUT_MS),
            0.0f, 1.0f);
    const float easeIn = t * t;  // Smooth drop & fade back down
    outOpacity = std::clamp(1.0f - easeIn, 0.0f, 1.0f);
    outYOffsetPx = easeIn * 20.0f * dpi;
}

void ExplorerWindow::tickToastTimer() {
    if (!hasActiveToast()) return;
    const auto now = std::chrono::steady_clock::now();
    const int64_t dtMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - toastLastTick).count();
    toastLastTick = now;
    if (modalActive || dtMs <= 0) return;

    const int64_t fadeOutStart = TOAST_FADE_IN_MS + toastHoldMs;
    const int64_t totalMs = fadeOutStart + TOAST_FADE_OUT_MS;
    const int64_t prevElapsed = toastElapsedMs;

    if (toastHovered) {
        // Allow fade-in to finish while hovered, and snap back to full opacity if hovered during fade-out.
        if (toastElapsedMs < TOAST_FADE_IN_MS) {
            toastElapsedMs = std::min(TOAST_FADE_IN_MS, toastElapsedMs + dtMs);
            uiDirty = true;
            needsRender = true;
        } else if (toastElapsedMs >= fadeOutStart) {
            toastElapsedMs = std::max<int64_t>(TOAST_FADE_IN_MS, fadeOutStart - 1);
            uiDirty = true;
            needsRender = true;
        }
        return;
    }

    toastElapsedMs += dtMs;
    if (toastElapsedMs >= totalMs) {
        dismissToast();
        return;
    }
    const bool wasAnimating = (prevElapsed < TOAST_FADE_IN_MS) || (prevElapsed >= fadeOutStart);
    const bool nowAnimating = (toastElapsedMs < TOAST_FADE_IN_MS) || (toastElapsedMs >= fadeOutStart);
    if (wasAnimating || nowAnimating) {
        uiDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::adjustThumbCellSize(const int deltaPx) {
    if (!thumbnailMode || deltaPx == 0) return;
    const int next = std::clamp(thumbLayout.cellSize + deltaPx, 96, 512);
    if (next == thumbLayout.cellSize) return;

    const int fbW = active().viewportWidth;
    const int fbH = active().viewportHeight;
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;

    // Keep the tile under the cursor (or top visible tile) anchored in place while scaling
    // instead of scrolling/jumping back to thumbSelected.
    std::optional<size_t> anchorIdx;
    double anchorOffsetFromGridTop = 0.0;
    if (!thumbFiles.empty() && fbW > 0 && fbH > 0) {
        const ThumbGridMetrics oldM = computeThumbMetrics(fbW, fbH);
        if (activeWindow() != nullptr) {
            double cx = 0.0, cy = 0.0;
            glfwGetCursorPos(activeWindow(), &cx, &cy);
            const int hit = hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
            if (hit >= 0 && static_cast<size_t>(hit) < thumbFiles.size()) {
                anchorIdx = static_cast<size_t>(hit);
            }
        }
        if (!anchorIdx.has_value()) {
            int firstRow = 0, lastRow = -1;
            oldM.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
            if (lastRow >= firstRow) {
                size_t rowStart = 0, rowEnd = 0;
                oldM.rowRange(firstRow, thumbFiles.size(), rowStart, rowEnd);
                if (rowStart < thumbFiles.size()) {
                    anchorIdx = rowStart;
                }
            }
        }
        if (anchorIdx.has_value()) {
            const ThumbTileBox oldBox = oldM.tileAt(*anchorIdx, thumbLayout.cellSize, pad);
            anchorOffsetFromGridTop = static_cast<double>(oldBox.y) - thumbScrollY;
        }
    }

    thumbLayout.cellSize = next;
    updateFolderSettings([next](AppSettings& s) { s.thumbCellSize = next; });

    if (!thumbFiles.empty() && fbW > 0 && fbH > 0) {
        const ThumbGridMetrics newM = computeThumbMetrics(fbW, fbH);
        if (anchorIdx.has_value()) {
            const ThumbTileBox newBox = newM.tileAt(*anchorIdx, thumbLayout.cellSize, pad);
            thumbScrollY = std::clamp(
                    static_cast<double>(newBox.y) - anchorOffsetFromGridTop,
                    0.0, newM.maxScrollY);
        } else {
            thumbScrollY = std::clamp(thumbScrollY, 0.0, newM.maxScrollY);
        }
    }

    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    needsRender = true;
}

void ExplorerWindow::toggleFavoritesFilter() {
    if (!thumbnailMode || showingEmptyMessage) return;
    reloadFavoritesIfChanged();
    if (!thumbFavoritesOnly) {
        if (!hasFavoritesInFolder()) {
            showToast("No Favorites", "No favorited images in this folder.", ModalTone::Warning);
            return;
        }
        thumbFavoritesOnly = true;
        const std::filesystem::path focusPath = focusedThumbPath();
        syncThumbFilesFromFolderIndex(
                focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
        thumbScrollY = 0.0;
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        uiDirty = true;
        needsRender = true;
        if (thumbFavoritesOnly) {
            log("Favorites filter enabled: " + std::to_string(thumbFiles.size()) + " items");
        }
    } else {
        thumbFavoritesOnly = false;
        const std::filesystem::path focusPath = focusedThumbPath();
        syncThumbFilesFromFolderIndex(
                focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::populateThumbAspectRatios(const bool probeUncachedImages) {
    thumbAspectRatios.assign(thumbFiles.size(), 1.0f);
    int probedCount = 0;
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (isThumbDirectory(i)) {
            thumbAspectRatios[i] = 1.0f;
            continue;
        }
        if (const auto slotIt = thumbFileToSlot.find(i); slotIt != thumbFileToSlot.end()) {
            const ThumbGpuSlot& slot = thumbGpuSlots[slotIt->second];
            if (slot.isFullFrameThumb && slot.width > 0 && slot.height > 0) {
                const float ar = std::clamp(
                        static_cast<float>(slot.width) / static_cast<float>(slot.height), 0.45f, 2.8f);
                thumbAspectRatios[i] = ar;
                if (shared != nullptr && !slot.pathKey.empty()) {
                    shared->cacheAspectRatio(slot.pathKey, ar);
                }
                continue;
            }
        }
        const std::string key = utf8FromPath(thumbFiles[i]);
        if (shared != nullptr) {
            if (const auto it = shared->aspectRatioCache.find(key); it != shared->aspectRatioCache.end()) {
                thumbAspectRatios[i] = it->second;
                continue;
            }
        }
        if (probeUncachedImages && probedCount < 48 && FolderIndex::isSupportedImageExtension(thumbFiles[i])) {
            int w = 0, h = 0, ch = 0;
            if (probeImageDimensions(thumbFiles[i], w, h, ch) && w > 0 && h > 0) {
                const float ar = std::clamp(
                        static_cast<float>(w) / static_cast<float>(h), 0.45f, 2.8f);
                thumbAspectRatios[i] = ar;
                if (shared != nullptr) {
                    shared->cacheAspectRatio(key, ar);
                }
            }
            probedCount++;
        }
    }
    thumbAspectGen++;
    cachedGalleryValid = false;
}

ThumbGridMetrics ExplorerWindow::computeThumbMetrics(const int fbWidth, const int fbHeight) const {
    const int gx = explorerRegions.gridRect.valid()
            ? std::max(0, static_cast<int>(std::lround(explorerRegions.gridRect.x0)))
            : 0;
    const int gy = explorerRegions.gridRect.valid()
            ? std::max(0, static_cast<int>(std::lround(explorerRegions.gridRect.y0)))
            : 0;
    const int gw = explorerRegions.gridRect.valid()
            ? std::max(1, static_cast<int>(std::lround(explorerRegions.gridRect.width())))
            : std::max(1, fbWidth);
    const int gh = explorerRegions.gridRect.valid()
            ? std::max(1, static_cast<int>(std::lround(explorerRegions.gridRect.height())))
            : std::max(1, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;

    if (thumbGalleryMode) {
        if (cachedGalleryValid &&
            cachedGalleryFbW == fbWidth &&
            cachedGalleryFbH == fbHeight &&
            cachedGalleryGridX == gx &&
            cachedGalleryGridW == gw &&
            cachedGalleryGridH == gh &&
            cachedGalleryCellSize == thumbLayout.cellSize &&
            cachedGalleryChrome == explorerChromeVisible &&
            cachedGalleryFolderGen == thumbFolderGen &&
            cachedGalleryAspectGen == thumbAspectGen &&
            cachedGalleryFileCount == thumbFiles.size() &&
            cachedGalleryDirCount == thumbDirCount) {
            return cachedGalleryMetrics;
        }

        auto buildGalleryWithReserve = [&](const int rightReserve) {
            ThumbGridMetrics m;
            m.fbWidth = std::max(1, fbWidth);
            m.fbHeight = std::max(1, fbHeight);
            m.gridX = gx;
            m.gridY = gy;
            m.gridW = gw;
            m.gridH = gh;
            m.galleryMode = true;
            m.stepX = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
            m.stepY = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
            m.gridLeft = gx + pad;

            const float gap = static_cast<float>(thumbLayout.thumbGap);
            const float targetH = static_cast<float>(thumbLayout.cellSize);
            const float usableW = std::max(targetH, static_cast<float>(gw - 2 * pad - rightReserve));
            m.cols = std::max(1, static_cast<int>(std::floor((usableW + gap) / (targetH + gap))));
            m.visibleRows = std::max(1, static_cast<int>(std::floor((static_cast<float>(gh - 2 * pad) + gap) / (targetH + gap))));

            const size_t n = thumbFiles.size();
            m.tiles.resize(n);
            float curY = static_cast<float>(pad);

            auto emitRow = [&](const size_t start, const size_t end, const float rowH, const bool justifyToEdge) {
                if (end <= start) return;
                const int rowIdx = static_cast<int>(m.rowSpans.size());
                const float hRounded = std::max(40.0f, std::round(rowH));
                float x = static_cast<float>(m.gridLeft);
                const float rightEdge = static_cast<float>(m.gridLeft) + usableW;
                for (size_t i = start; i < end; i++) {
                    const float ar = (i < thumbAspectRatios.size()) ? thumbAspectRatios[i] : 1.0f;
                    float w = std::max(36.0f, std::round(ar * hRounded));
                    if (justifyToEdge && i + 1 == end) {
                        w = std::max(36.0f, rightEdge - x);
                    }
                    m.tiles[i] = {x, curY, w, hRounded, rowIdx};
                    x += w + gap;
                }
                m.rowSpans.push_back({start, end, curY, curY + hRounded});
                curY += hRounded + gap;
            };

            // Folders and files flow together continuously in Google Photos-style justified rows
            // (folders first at 1:1 aspect ratio, followed immediately by files with no blank gap).
            size_t rowStart = 0;
            float sumAr = 0.0f;
            for (size_t i = 0; i < n; i++) {
                const float ar = (i < thumbAspectRatios.size()) ? thumbAspectRatios[i] : 1.0f;
                sumAr += ar;
                const size_t count = i - rowStart + 1;
                const float naturalW = sumAr * targetH + static_cast<float>(count - 1) * gap;
                if (naturalW >= usableW) {
                    const float availForMedia = std::max(48.0f, usableW - static_cast<float>(count - 1) * gap);
                    const float exactH = std::clamp(availForMedia / std::max(0.2f, sumAr),
                            targetH * 0.56f, targetH * 1.48f);
                    emitRow(rowStart, i + 1, exactH, /*justifyToEdge=*/true);
                    rowStart = i + 1;
                    sumAr = 0.0f;
                }
            }
            if (rowStart < n) {
                const size_t count = n - rowStart;
                const float naturalW = sumAr * targetH + static_cast<float>(count - 1) * gap;
                // If the final row is nearly full (>82%), gently justify it; otherwise keep targetH.
                if (naturalW >= usableW * 0.82f) {
                    const float availForMedia = std::max(48.0f, usableW - static_cast<float>(count - 1) * gap);
                    const float exactH = std::clamp(availForMedia / std::max(0.2f, sumAr),
                            targetH * 0.72f, targetH * 1.25f);
                    emitRow(rowStart, n, exactH, /*justifyToEdge=*/true);
                } else {
                    emitRow(rowStart, n, targetH, /*justifyToEdge=*/false);
                }
            }

            m.rows = static_cast<int>(m.rowSpans.size());
            const double contentH = m.rowSpans.empty()
                    ? static_cast<double>(gh)
                    : static_cast<double>(m.rowSpans.back().y1 + static_cast<float>(pad));
            m.maxScrollY = std::max(0.0, contentH - static_cast<double>(gh));
            return m;
        };

        ThumbGridMetrics noBar = buildGalleryWithReserve(0);
        ThumbGridMetrics finalM = (noBar.maxScrollY <= 0.0)
                ? std::move(noBar)
                : buildGalleryWithReserve(thumbLayout.scrollbarSpace());
        cachedGalleryMetrics = finalM;
        cachedGalleryValid = true;
        cachedGalleryFbW = fbWidth;
        cachedGalleryFbH = fbHeight;
        cachedGalleryGridX = gx;
        cachedGalleryGridW = gw;
        cachedGalleryGridH = gh;
        cachedGalleryCellSize = thumbLayout.cellSize;
        cachedGalleryChrome = explorerChromeVisible;
        cachedGalleryFolderGen = thumbFolderGen;
        cachedGalleryAspectGen = thumbAspectGen;
        cachedGalleryFileCount = thumbFiles.size();
        cachedGalleryDirCount = thumbDirCount;
        return finalM;
    }

    auto layoutWithReserve = [&](const int rightReserve) {
        ThumbGridMetrics m;
        m.fbWidth = std::max(1, fbWidth);
        m.fbHeight = std::max(1, fbHeight);
        m.gridX = gx;
        m.gridY = gy;
        m.gridW = gw;
        m.gridH = gh;
        m.stepX = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
        m.stepY = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);

        const int usableW = std::max(thumbLayout.cellSize, gw - 2 * pad - rightReserve);
        m.cols = std::max(1, (usableW + thumbLayout.thumbGap) / m.stepX);
        const int totalGridW = m.cols * thumbLayout.cellSize + (m.cols - 1) * thumbLayout.thumbGap;
        m.gridLeft = gx + (explorerChromeVisible
                ? pad
                : std::max(pad, (gw - rightReserve - totalGridW) / 2));

        m.rows = thumbFiles.empty()
                ? 0
                : static_cast<int>((thumbFiles.size() + static_cast<size_t>(m.cols) - 1) / static_cast<size_t>(m.cols));
        m.visibleRows = std::max(1, (gh - 2 * pad + thumbLayout.thumbGap) / m.stepY);

        const int contentH = m.rows == 0
                ? gh
                : (2 * pad + m.rows * thumbLayout.cellSize + std::max(0, m.rows - 1) * thumbLayout.thumbGap);
        m.maxScrollY = std::max(0.0, static_cast<double>(contentH - gh));
        return m;
    };

    ThumbGridMetrics noBar = layoutWithReserve(0);
    if (noBar.maxScrollY <= 0.0) {
        return noBar;
    }
    return layoutWithReserve(thumbLayout.scrollbarSpace());
}

int ExplorerWindow::hitTestThumbnail(const int clientX, const int clientY) const {
    if (!thumbnailMode || thumbFiles.empty()) return -1;
    const int fbWidth = active().viewportWidth;
    const int fbHeight = active().viewportHeight;
    if (fbWidth <= 0 || fbHeight <= 0) return -1;
    if (explorerRegions.gridRect.valid() &&
        !explorerRegions.gridRect.contains(static_cast<float>(clientX), static_cast<float>(clientY))) {
        return -1;
    }

    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    const double contentY = static_cast<double>(clientY - m.gridY) + thumbScrollY;
    if (m.galleryMode) {
        int firstRow = 0, lastRow = -1;
        m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
        const float px = static_cast<float>(clientX);
        const float py = static_cast<float>(contentY);
        for (int row = firstRow; row <= lastRow; row++) {
            size_t rStart = 0, rEnd = 0;
            m.rowRange(row, thumbFiles.size(), rStart, rEnd);
            for (size_t idx = rStart; idx < rEnd; idx++) {
                const ThumbTileBox b = m.tileAt(idx, thumbLayout.cellSize, pad);
                if (px >= b.x && px < b.x + b.w && py >= b.y && py < b.y + b.h) {
                    return static_cast<int>(idx);
                }
            }
        }
        return -1;
    }
    const int relX = clientX - m.gridLeft;
    const double relY = contentY - pad;
    if (relX < 0 || relY < 0.0) return -1;

    const int col = relX / m.stepX;
    const int row = static_cast<int>(relY) / m.stepY;
    if (col < 0 || col >= m.cols || row < 0 || row >= m.rows) return -1;

    const int inCellX = relX - col * m.stepX;
    const double inCellY = relY - static_cast<double>(row) * m.stepY;
    if (inCellX >= thumbLayout.cellSize || inCellY >= thumbLayout.cellSize) return -1;

    const size_t idx = static_cast<size_t>(row) * static_cast<size_t>(m.cols) + static_cast<size_t>(col);
    if (idx >= thumbFiles.size()) return -1;
    return static_cast<int>(idx);
}

std::vector<uint8_t> ExplorerWindow::renderThumbPlaceholderRgba(
        const int dim, const std::string& label,
        const uint8_t bgR, const uint8_t bgG, const uint8_t bgB,
        const uint8_t borderR, const uint8_t borderG, const uint8_t borderB,
        const uint8_t textR, const uint8_t textG, const uint8_t textB) {
    std::vector<uint8_t> rgba(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 255);
    for (int y = 0; y < dim; y++) {
        for (int x = 0; x < dim; x++) {
            const bool border = (x < 2 || y < 2 || x >= dim - 2 || y >= dim - 2);
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(dim) + static_cast<size_t>(x)) * 4u;
            rgba[o + 0] = border ? borderR : bgR;
            rgba[o + 1] = border ? borderG : bgG;
            rgba[o + 2] = border ? borderB : bgB;
            rgba[o + 3] = 255;
        }
    }
    platform::drawCenteredTextOnRgba(
            rgba.data(), dim, dim,
            16, 16, dim - 16, dim - 16,
            label, std::max(18, dim / 12), false, textR, textG, textB, true);
    return rgba;
}

void ExplorerWindow::uploadThumbPlaceholderLayer(const uint32_t layer, const std::vector<uint8_t>& rgba) {
    auto mips = ThumbCache::buildMipChain(
            rgba.data(), ThumbCache::MAX_THUMB_DIM, ThumbCache::MAX_THUMB_DIM, /*opaqueEdgeClamp=*/true);
    const size_t uploadLevels = std::min<size_t>(mips.size(), THUMB_TEXTURE_MIP_LEVELS);
    for (uint8_t level = 0; level < uploadLevels; level++) {
        auto& m = mips[level];
        thumbArrayTexture->setImage(*engine, level,
                0, 0, layer,
                static_cast<uint32_t>(m.width),
                static_cast<uint32_t>(m.height),
                1,
                pixelBufferFromVector(std::move(m.rgba),
                        filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    }
}

void ExplorerWindow::ensureThumbResourcesInitialized() {
    if (thumbArrayTexture != nullptr) return;

    thumbArrayTexture = filament::Texture::Builder()
            .width(ThumbCache::MAX_THUMB_DIM)
            .height(ThumbCache::MAX_THUMB_DIM)
            .depth(THUMB_GPU_LAYERS)
            .levels(THUMB_TEXTURE_MIP_LEVELS)
            .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
            .format(filament::Texture::InternalFormat::SRGB8_A8)
            .build(*engine);

    static const std::vector<uint8_t> kLoadingPlaceholder = renderThumbPlaceholderRgba(
            ThumbCache::MAX_THUMB_DIM, "Rendering...",
            28, 31, 37, 46, 51, 61, 168, 178, 194);
    static const std::vector<uint8_t> kFailedPlaceholder = renderThumbPlaceholderRgba(
            ThumbCache::MAX_THUMB_DIM, "Unavailable",
            44, 24, 26, 72, 38, 42, 204, 150, 154);
    uploadThumbPlaceholderLayer(THUMB_LOADING_LAYER, kLoadingPlaceholder);
    uploadThumbPlaceholderLayer(THUMB_FAILED_LAYER, kFailedPlaceholder);

    if (thumbMaterialInstance == nullptr) {
        thumbMaterialInstance = shared->thumbMaterial->createInstance();
        thumbMaterialInstance->setParameter("background", float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
    }
    thumbMaterialInstance->setParameter("thumbs", thumbArrayTexture, thumbArraySampler());
    // Submit the array texture allocation and placeholder uploads immediately instead of batching
    // them with dozens of subsequent thumbnail staging copies.
    engine->flush();

    thumbCache.start();
}

WindowRect ExplorerWindow::defaultExplorerWindowRect(const MonitorBounds& monitor) {
    const int targetW = std::clamp(static_cast<int>(std::lround(monitor.width * 0.78)), 640, monitor.width);
    const int targetH = std::clamp(static_cast<int>(std::lround(monitor.height * 0.78)), 440, monitor.height);
    return {
        monitor.x + (monitor.width - targetW) / 2,
        monitor.y + (monitor.height - targetH) / 2,
        targetW,
        targetH
    };
}

void ExplorerWindow::syncUiFontTextureIfNeeded() {
    if (shared == nullptr) return;
    const float dpi = currentDpiScale();
    const int dpiKey = SharedRuntime::quantizeUiDpi(dpi);
    SharedRuntime::DpiFontEntry& entry = shared->getOrCreateUiFont(dpi);
    if (uiMaterialInstance != nullptr && entry.texture != nullptr &&
        (boundUiFontDpiKey != dpiKey || boundUiFontTexture != entry.texture)) {
        filament::TextureSampler sampler(
                filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        uiMaterialInstance->setParameter("fontAtlas", entry.texture, sampler);
        boundUiFontDpiKey = dpiKey;
        boundUiFontTexture = entry.texture;
    }
    boundUiFontGen = entry.uploadedGen;
}

void ExplorerWindow::ensureNavTreeLoaded() {
    if (navInitialized || shared == nullptr) return;
    shared->ensureTemplateNavTreeLoaded();
    navRoots = shared->templateNavRoots;
    navInitialized = true;
    navRowsCacheDirty = true;
}

NavTreeItem* ExplorerWindow::findNavTreeItem(std::vector<NavTreeItem>& items, const uint64_t nodeId) {
    for (NavTreeItem& item : items) {
        if (item.node.id == nodeId) return &item;
        if (NavTreeItem* found = findNavTreeItem(item.children, nodeId)) return found;
    }
    return nullptr;
}

void ExplorerWindow::flattenNavTree(
        const std::vector<NavTreeItem>& items,
        const std::filesystem::path& activeDir,
        std::vector<ExplorerNavRow>& out) {
    for (const NavTreeItem& item : items) {
        ExplorerNavRow row;
        row.nodeId = item.node.id;
        row.label = item.node.label;
        row.depth = item.depth;
        row.hasChildren = item.node.hasChildren;
        row.expanded = item.expanded;
        row.isPinned = item.node.isPinned;
        row.selected = !activeDir.empty() && !item.node.fsPath.empty() && pathsEqual(item.node.fsPath, activeDir);
        if (shared != nullptr) {
            if (const auto it = shared->navIconKeyToLayer.find(
                    !item.node.iconKey.empty() ? item.node.iconKey : ("node:" + std::to_string(item.node.id)));
                it != shared->navIconKeyToLayer.end()) {
                row.iconLayer = it->second;
            }
        }
        out.push_back(std::move(row));
        if (item.expanded && !item.children.empty()) {
            flattenNavTree(item.children, activeDir, out);
        }
    }
}

std::vector<ExplorerBreadcrumb> ExplorerWindow::buildBreadcrumbsForPath(const std::filesystem::path& dirPath) {
    std::vector<ExplorerBreadcrumb> crumbs;
    if (dirPath.empty()) return crumbs;
    std::filesystem::path acc;
    for (const std::filesystem::path& part : dirPath) {
        const std::string s = utf8FromPath(part);
        if (s.empty() || s == "\\" || s == "/") {
            acc /= part;
            continue;
        }
        acc /= part;
        std::filesystem::path target = acc;
        // Ensure Windows drive roots keep their trailing separator ("C:\") for directory validity.
        if (s.size() == 2 && s[1] == ':') {
            target = pathFromUtf8(s + "\\");
            acc = target;
        }
        crumbs.push_back({s, target});
    }
    return crumbs;
}

std::string ExplorerWindow::folderDisplayName(const std::filesystem::path& dirPath) {
    if (dirPath.empty()) return "Explorer";
    const std::filesystem::path clean = stripTrailingSeparators(dirPath);
    const std::string name = utf8FromPath(clean.filename());
    if (!name.empty()) return name;
    return utf8FromPath(clean);
}

void ExplorerWindow::ensureUiResourcesInitialized() {
    if (engine == nullptr || shared == nullptr) return;
    const float dpi = currentDpiScale();
    shared->ensureUiSharedInitialized(dpi);
    if (uiMaterialInstance == nullptr) {
        explorerTheme = ExplorerTheme::fromWindowsSystem();
        uiMaterialInstance = shared->uiMaterial->createInstance();
        filament::TextureSampler sampler(
                filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        uiMaterialInstance->setParameter("iconAtlas", shared->uiIconArrayTexture, sampler);
        boundUiFontDpiKey = 0;
        boundUiFontTexture = nullptr;
        boundUiFontGen = 0;
    }
    syncUiFontTextureIfNeeded();
    ensureNavTreeLoaded();
}

void ExplorerWindow::syncActiveTabState(const std::filesystem::path& dir) {
    if (explorerTabs.empty()) {
        ExplorerTab t;
        t.directory = dir;
        explorerTabs.push_back(std::move(t));
        activeTabIndex = 0;
    } else if (activeTabIndex >= explorerTabs.size()) {
        activeTabIndex = explorerTabs.size() - 1;
    }
    ExplorerTab& tab = explorerTabs[activeTabIndex];
    tab.directory = dir;
    tab.favoritesOnly = thumbFavoritesOnly;
    tab.scrollY = thumbScrollY;
    if (thumbSelected < thumbFiles.size()) {
        tab.selectedPath = thumbFiles[thumbSelected];
    } else {
        tab.selectedPath.clear();
    }
}

const std::string& ExplorerWindow::cachedThumbFilenameUtf8(const size_t idx) {
    if (thumbFilenamesUtf8.size() != thumbFiles.size()) {
        thumbFilenamesUtf8.assign(thumbFiles.size(), {});
    }
    std::string& cached = thumbFilenamesUtf8[idx];
    if (cached.empty() && idx < thumbFiles.size()) {
        cached = utf8FromPath(thumbFiles[idx].filename());
    }
    return cached;
}

void ExplorerWindow::prepareExplorerStateAndRegions(const int fbWidth, const int fbHeight) {
    ensureUiResourcesInitialized();
    const float dpi = currentDpiScale();
    const std::filesystem::path curDir = activeFolderPath();
    syncActiveTabState(curDir);

    explorerState.chromeVisible = explorerChromeVisible;
    explorerState.maximized = explorerMaximized;
    explorerState.focused = explorerFocused;
    explorerState.captionsVisible = thumbCaptionsVisible;
    explorerState.galleryMode = thumbGalleryMode;
    explorerState.onlineMediaArt = onlineMediaArt;
    explorerState.useMoviePosters = useMoviePosters;
    explorerState.hasTmdbApiKey = (shared != nullptr) && shared->mediaArt.hasTmdbApiKey();
    explorerState.favoritesOnly = thumbFavoritesOnly;
    explorerState.selectedCount = thumbSelection.size();
    explorerState.canDedupe = folderIndex.isReady() && folderIndex.imageCount() >= 2;
    explorerState.hasFolderFavorites = hasFavoritesInFolder(curDir);
    explorerState.sortOrder = (folderIndex.sortOrder() == FolderSortOrder::Name) ? 1 : 0;
    explorerState.sortAscending = folderIndex.sortAscending();
    explorerState.thumbCellSize = thumbLayout.cellSize;
    explorerState.openDropdown = openDropdown;
    explorerState.filterType = thumbFilterType;
    explorerState.filterOrient = thumbFilterOrient;
    explorerState.filterColor = thumbFilterColor;
    explorerState.similarReviewActive = similarReviewActive;
    if (!explorerFocused && searchDragSelecting) {
        searchDragSelecting = false;
    }
    explorerState.searchQuery = searchInput.text;
    explorerState.searchFocused = searchFocused;
    explorerState.searchCaretPos = std::min(searchInput.caretByte, searchInput.text.size());
    explorerState.searchSelAnchor = std::min(searchInput.selAnchorByte, searchInput.text.size());
    if (searchFocused) {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - searchCaretEpoch).count();
        explorerState.searchCaretVisible = ((ms / 530) % 2) == 0;
        lastSearchCaretVisible = explorerState.searchCaretVisible;
    } else {
        explorerState.searchCaretVisible = false;
    }
    explorerState.navPaneWidthDip = navPaneWidthDip;
    explorerState.navScrollY = navScrollY;
    explorerState.navScrollbarDragging = navScrollbarDragging;
    explorerState.gridScrollY = thumbScrollY;
    explorerState.gridScrollbarDragging = gridScrollbarDragging;
    explorerState.pressed = explorerPressedHit;
    explorerState.draggingTabIndex = tabDragging ? static_cast<int>(tabDragIndex) : -1;
    explorerState.draggingTabOffsetX = tabDragging ? tabDragOffsetX : 0.0f;

    const ExplorerTab& activeTab = explorerTabs[activeTabIndex];
    explorerState.canGoBack = !activeTab.backHistory.empty();
    explorerState.canGoForward = !activeTab.forwardHistory.empty();
    const std::filesystem::path parentDir = curDir.empty() ? std::filesystem::path{} : stripTrailingSeparators(curDir.parent_path());
    explorerState.canGoUp = !parentDir.empty() && !pathsEqual(parentDir, curDir);

    if (cachedBreadcrumbDir.empty() || !pathsEqual(cachedBreadcrumbDir, curDir)) {
        cachedBreadcrumbDir = curDir;
        explorerState.activeFolderName = folderDisplayName(curDir);
        explorerState.breadcrumbs = buildBreadcrumbsForPath(curDir);
    }

    // Only rebuild tab views if count, active index, or any tab directory/icon changed.
    bool tabsNeedRebuild = explorerState.tabs.size() != explorerTabs.size();
    if (!tabsNeedRebuild) {
        for (size_t i = 0; i < explorerTabs.size(); i++) {
            const int tabIconLayer = (shared != nullptr)
                    ? shared->getOrLoadFolderIconLayer(explorerTabs[i].directory)
                    : -1;
            if (explorerState.tabs[i].active != (i == activeTabIndex) ||
                explorerState.tabs[i].iconLayer != tabIconLayer ||
                explorerState.tabs[i].directory != explorerTabs[i].directory) {
                tabsNeedRebuild = true;
                break;
            }
        }
    }
    if (tabsNeedRebuild) {
        explorerState.tabs.clear();
        explorerState.tabs.reserve(explorerTabs.size());
        for (size_t i = 0; i < explorerTabs.size(); i++) {
            ExplorerTabView tv;
            tv.title = folderDisplayName(explorerTabs[i].directory);
            tv.directory = explorerTabs[i].directory;
            tv.active = (i == activeTabIndex);
            tv.iconLayer = (shared != nullptr)
                    ? shared->getOrLoadFolderIconLayer(explorerTabs[i].directory)
                    : -1;
            explorerState.tabs.push_back(std::move(tv));
        }
    }

    if (navRowsCacheDirty || cachedNavActiveDir.empty() != curDir.empty() ||
        (!curDir.empty() && !pathsEqual(cachedNavActiveDir, curDir))) {
        explorerState.navRows.clear();
        flattenNavTree(navRoots, curDir, explorerState.navRows);
        cachedNavActiveDir = curDir;
        navRowsCacheDirty = false;
    }

    // Status bar text (cache selected file size query so resize does zero disk I/O!).
    std::string leftStatus = std::to_string(thumbFiles.size()) + (thumbFiles.size() == 1 ? " item" : " items");
    if (similarReviewActive) {
        leftStatus += "  |  Similar: " + std::to_string(similarGroupCount) +
                (similarGroupCount == 1 ? " group" : " groups") + " (Esc to exit)";
    } else if (explorerState.hasActiveFilter()) {
        static constexpr const char* kColorNames[10] = {
            "", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Dark", "Light"
        };
        std::string tag;
        if (!searchInput.text.empty()) tag += "\"" + searchInput.text + "\"";
        if (thumbFilterType != ExplorerFilterType::All) {
            if (!tag.empty()) tag += ", ";
            tag += (thumbFilterType == ExplorerFilterType::Images) ? "Images"
                    : (thumbFilterType == ExplorerFilterType::Videos) ? "Videos"
                    : (thumbFilterType == ExplorerFilterType::Animated) ? "Animated" : "Folders";
        }
        if (thumbFilterOrient != ExplorerOrientationFilter::Any) {
            if (!tag.empty()) tag += ", ";
            tag += (thumbFilterOrient == ExplorerOrientationFilter::Landscape) ? "Landscape"
                    : (thumbFilterOrient == ExplorerOrientationFilter::Portrait) ? "Portrait" : "Square";
        }
        if (thumbFilterColor >= 1 && thumbFilterColor <= 9) {
            if (!tag.empty()) tag += ", ";
            tag += kColorNames[thumbFilterColor];
        }
        if (thumbFavoritesOnly) {
            if (!tag.empty()) tag += ", ";
            tag += "Favorites";
        }
        if (!tag.empty()) leftStatus += "  [Filter: " + tag + "]";
    }
    if (thumbSelection.size() > 1) {
        leftStatus += "  |  " + std::to_string(thumbSelection.size()) + " selected";
    } else if (const std::optional<size_t> selIdx = activeThumbIndex(); selIdx.has_value()) {
        const std::filesystem::path& sel = thumbFiles[*selIdx];
        leftStatus += "  |  " + cachedThumbFilenameUtf8(*selIdx);
        if (!isThumbDirectory(*selIdx)) {
            if (cachedStatusFolderGen != thumbFolderGen || cachedStatusPath != sel) {
                cachedStatusPath = sel;
                cachedStatusFolderGen = thumbFolderGen;
                cachedStatusSizeSuffix.clear();
                const platform::FileTimes ft = platform::queryFileTimes(sel);
                if (ft.valid) {
                    cachedStatusSizeSuffix = "  (" + formatBytes(ft.sizeBytes) + ")";
                }
            }
            leftStatus += cachedStatusSizeSuffix;
        }
    }
    explorerState.statusLeftText = std::move(leftStatus);
    explorerState.statusRightText = std::to_string(thumbLayout.cellSize) + "px";

    explorerRegions = computeExplorerRegions(fbWidth, fbHeight, dpi, explorerTheme, explorerState, uiFontForWindow());
    const ThumbGridMetrics gm = computeThumbMetrics(fbWidth, fbHeight);
    explorerState.gridMaxScrollY = gm.maxScrollY;
    explorerState.gridViewportH = static_cast<double>(gm.gridH);
    explorerState.gridScrollY = std::clamp(thumbScrollY, 0.0, gm.maxScrollY);
    updateExplorerGridScrollbar(explorerRegions, explorerState);
    navScrollY = std::clamp(navScrollY, 0.0f, explorerRegions.navMaxScrollY);
    explorerState.navScrollY = navScrollY;
}

void ExplorerWindow::tryConfirmActiveModal() {
    if (!modalActive || modalState.config.isProgress) return;
    if (modalState.config.hasInput && modalValidator) {
        const std::string err = modalValidator(modalState.inputText);
        if (!err.empty()) {
            modalState.errorText = err;
            uiDirty = true;
            needsRender = true;
            return;
        }
    }
    modalState.accepted = true;
    modalState.finished = true;
}

void ExplorerWindow::openModalDialog(
        ModalDialogConfig cfg,
        std::function<std::string(const std::string&)> validator,
        ModalCompleteFn onComplete) {
    if (activeWindow() == nullptr || modalActive) {
        if (onComplete) onComplete(false, {}, false);
        return;
    }
    closeContextMenu();
    stopVideoPreview();
    ensureUiResourcesInitialized();

    modalState.init(std::move(cfg));
    modalValidator = std::move(validator);
    modalOnComplete = std::move(onComplete);
    modalCaretEpoch = std::chrono::steady_clock::now();
    lastModalCaretVisible = true;
    modalActive = true;
    resetCursorIdle(true);
    windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::openConfirmModal(
        const ModalTone tone,
        const std::string& title,
        const std::string& message,
        const std::string& confirmLabel,
        const std::string& cancelLabel,
        std::function<void(bool accepted)> onComplete) {
    ModalDialogConfig cfg;
    cfg.tone = tone;
    cfg.title = title;
    cfg.message = message;
    cfg.confirmLabel = confirmLabel;
    cfg.cancelLabel = cancelLabel;
    cfg.hasInput = false;
    openModalDialog(std::move(cfg), nullptr,
            [cb = std::move(onComplete)](const bool accepted, std::string, bool) {
                if (cb) cb(accepted);
            });
}

void ExplorerWindow::openInputModal(
        const ModalTone tone,
        const std::string& title,
        const std::string& message,
        const std::string& initialValue,
        const bool selectStemOnly,
        const std::string& confirmLabel,
        std::function<std::string(const std::string&)> validator,
        std::function<void(std::optional<std::string>)> onComplete) {
    ModalDialogConfig cfg;
    cfg.tone = tone;
    cfg.title = title;
    cfg.message = message;
    cfg.confirmLabel = confirmLabel;
    cfg.cancelLabel = "Cancel";
    cfg.hasInput = true;
    cfg.initialInput = initialValue;
    cfg.selectStemOnly = selectStemOnly;
    openModalDialog(std::move(cfg), std::move(validator),
            [cb = std::move(onComplete)](const bool accepted, std::string text, bool) {
                if (!cb) return;
                if (accepted) cb(std::move(text));
                else cb(std::nullopt);
            });
}

ProgressModalHost ExplorerWindow::makeProgressModalHost(
        const ModalTone tone,
        const std::string& title,
        const std::string& initialStatus) {
    ProgressModalHost host;
    host.open = [this, tone, title, initialStatus]() {
        if (activeWindow() == nullptr) return;
        stopVideoPreview();
        ensureUiResourcesInitialized();
        ModalDialogConfig cfg;
        cfg.tone = tone;
        cfg.title = title;
        cfg.message = initialStatus;
        cfg.cancelLabel = "Cancel";
        cfg.isProgress = true;
        modalState.init(std::move(cfg));
        modalValidator = nullptr;
        modalOnComplete = nullptr;
        modalActive = true;
        resetCursorIdle(true);
        windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
        uiDirty = true;
        needsRender = true;
    };
    host.update = [this](const std::string& statusText, const float fraction) {
        if (!modalActive || !modalState.config.isProgress) return;
        if (!statusText.empty() && !modalState.progressCanceling) {
            modalState.config.message = statusText;
        }
        modalState.progressFraction = std::clamp(fraction, 0.0f, 1.0f);
        uiDirty = true;
        needsRender = true;
    };
    host.checkCancel = [this]() -> bool {
        const bool closing = closeRequested ||
                (slots[0].window != nullptr && glfwWindowShouldClose(slots[0].window)) ||
                (slots[1].window != nullptr && glfwWindowShouldClose(slots[1].window));
        if (closing && modalActive && modalState.config.isProgress && !modalState.progressCanceling) {
            modalState.progressCanceling = true;
            uiDirty = true;
            needsRender = true;
        }
        return closing || (modalActive && modalState.config.isProgress && modalState.progressCanceling);
    };
    host.close = [this]() {
        if (!modalActive || !modalState.config.isProgress) return;
        modalActive = false;
        modalValidator = nullptr;
        modalOnComplete = nullptr;
        windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
        resetCursorIdle(true);
        if (!thumbnailMode) {
            uiMesh.hide(scene);
        }
        uiDirty = true;
        needsRender = true;
    };
    return host;
}

void ExplorerWindow::startProgressTask(
        const ModalTone tone,
        const std::string& title,
        const std::string& initialStatus,
        const size_t totalCount,
        ActiveProgressTask::WorkerFn workerFn,
        ActiveProgressTask::TickFn onTick,
        ActiveProgressTask::CompleteFn onComplete,
        const int showAfterMs) {
    if (activeProgressTask != nullptr) return;
    transferInProgress = true;
    resetCursorIdle(true);
    activeProgressTask = std::make_unique<ActiveProgressTask>(
            makeProgressModalHost(tone, title, initialStatus),
            title,
            initialStatus,
            totalCount,
            std::move(workerFn),
            std::move(onTick),
            std::move(onComplete),
            showAfterMs);
}

void ExplorerWindow::tickActiveModalAndTasks() {
    if (activeProgressTask != nullptr) {
        if (activeProgressTask->tick()) {
            const bool cancelled = activeProgressTask->wasCancelled();
            auto onComplete = activeProgressTask->takeOnComplete();
            activeProgressTask.reset();
            transferInProgress = false;
            resetCursorIdle(true);
            if (onComplete) {
                onComplete(cancelled);
            }
        }
    }

    if (modalActive && !modalState.config.isProgress) {
        const bool closing = closeRequested ||
                (slots[0].window != nullptr && glfwWindowShouldClose(slots[0].window)) ||
                (slots[1].window != nullptr && glfwWindowShouldClose(slots[1].window));
        if (modalState.finished || closing) {
            const bool accepted = modalState.accepted && !closing;
            std::string inputText = modalState.inputText;
            const bool checkboxChecked = modalState.config.checkboxChecked;
            ModalCompleteFn onComplete = std::move(modalOnComplete);
            modalActive = false;
            modalValidator = nullptr;
            modalOnComplete = nullptr;
            windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
            resetCursorIdle(true);
            if (!thumbnailMode) {
                uiMesh.hide(scene);
            }
            uiDirty = true;
            needsRender = true;
            if (onComplete) {
                onComplete(accepted, std::move(inputText), checkboxChecked);
            }
        } else if (modalState.config.hasInput) {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - modalCaretEpoch).count();
            const bool vis = ((ms / 530) % 2) == 0;
            if (vis != lastModalCaretVisible) {
                lastModalCaretVisible = vis;
                uiDirty = true;
                needsRender = true;
            }
        }
    }

    pollAsyncFilterJob();
}

void ExplorerWindow::rebuildExplorerUiMesh(const int fbWidth, const int fbHeight, const bool alreadyPrepared) {
    if (engine == nullptr || scene == nullptr) return;
    if (!thumbnailMode && !modalActive && !hasActiveToast() && !contextMenu.isOpen()) {
        uiMesh.hide(scene);
        toastLayout = {};
        modalLayout = {};
        uiDirty = false;
        return;
    }
    ensureUiResourcesInitialized();

    const float dpi = currentDpiScale();
    int uiOffX = 0, uiOffY = 0, uiW = fbWidth, uiH = fbHeight;
    if (!thumbnailMode && useMonitorBackdropWindow()) {
        activeImageViewportSize(fbWidth, fbHeight, uiOffX, uiOffY, uiW, uiH);
    }

    UiFontAtlas& uiFont = uiFontForWindow();
    std::vector<UiVertex> vertices;
    std::vector<uint32_t> indices;

    // If building the UI mesh rasterizes a new glyph/icon, Cobbletext repacks the entire atlas
    // (changing UVs of glyphs emitted earlier in the same pass). Re-emit once when atlasGeneration
    // advances so every vertex UV is guaranteed to match the uploaded atlas texture on Frame 1.
    for (int pass = 0; pass < 2; pass++) {
        const uint64_t genBefore = uiFont.atlasGeneration();
        vertices.clear();
        indices.clear();
        if (thumbnailMode) {
            if (pass == 0 && !alreadyPrepared) {
                prepareExplorerStateAndRegions(fbWidth, fbHeight);
            }
            explorerState.visibleCaptions = currentVisibleCaptions;
            explorerState.visibleTvOverlays = currentVisibleTvOverlays;
            explorerState.visibleSelectedTiles = currentSelectedTiles;
            buildExplorerUiMesh(explorerRegions, explorerTheme, explorerState, uiFont, vertices, indices);
        }
        if (hasActiveToast() && !modalActive) {
            ToastNotification tn;
            tn.tone = toastTone;
            tn.title = toastTitle;
            tn.message = toastMessage;
            currentToastAnim(dpi, tn.opacity, tn.yOffsetPx);
            tn.closeHovered = toastCloseHovered;
            const float toastAreaLeft = (thumbnailMode && explorerChromeVisible && explorerRegions.gridRect.valid())
                    ? explorerRegions.gridRect.x0
                    : 0.0f;
            const float toastAreaRight = (thumbnailMode && explorerChromeVisible && explorerRegions.gridRect.valid())
                    ? explorerRegions.gridRect.x1
                    : static_cast<float>(uiW);
            const float bottomMarginPx = (thumbnailMode && explorerChromeVisible && explorerRegions.statusBar.valid())
                    ? (explorerRegions.statusBar.height() + 18.0f * dpi)
                    : (22.0f * dpi);
            const ToastLayout localLayout = computeToastLayout(
                    uiW, uiH, dpi, toastAreaLeft, toastAreaRight, bottomMarginPx, tn, uiFont);
            appendToastNotificationMesh(
                    uiW, uiH, dpi, localLayout, tn, uiFont, vertices, indices);
            toastLayout = localLayout;
            toastLayout.card.x0 += static_cast<float>(uiOffX);
            toastLayout.card.y0 += static_cast<float>(uiOffY);
            toastLayout.card.x1 += static_cast<float>(uiOffX);
            toastLayout.card.y1 += static_cast<float>(uiOffY);
            toastLayout.closeBtn.x0 += static_cast<float>(uiOffX);
            toastLayout.closeBtn.y0 += static_cast<float>(uiOffY);
            toastLayout.closeBtn.x1 += static_cast<float>(uiOffX);
            toastLayout.closeBtn.y1 += static_cast<float>(uiOffY);
        } else {
            toastLayout = {};
        }
        if (contextMenu.isOpen() && !modalActive) {
            UiMeshBuilder menuMb(uiW, uiH, vertices, indices);
            contextMenu.renderVulkan(menuMb, uiFont, explorerTheme, uiW, uiH, dpi);
        }
        if (modalActive) {
            const ModalDialogLayout localModal = computeModalDialogLayout(uiW, uiH, dpi, modalState, uiFont);
            appendModalDialogMesh(localModal, explorerTheme, modalState, uiFont, vertices, indices);
            modalLayout = localModal;
            if (uiOffX != 0 || uiOffY != 0) {
                const auto offsetRect = [uiOffX, uiOffY](UiRect& r) {
                    if (!r.valid()) return;
                    r.x0 += static_cast<float>(uiOffX);
                    r.y0 += static_cast<float>(uiOffY);
                    r.x1 += static_cast<float>(uiOffX);
                    r.y1 += static_cast<float>(uiOffY);
                };
                offsetRect(modalLayout.card);
                offsetRect(modalLayout.footer);
                offsetRect(modalLayout.bannerArea);
                offsetRect(modalLayout.contentArea);
                offsetRect(modalLayout.inputBox);
                offsetRect(modalLayout.progressTrack);
                offsetRect(modalLayout.cancelBtn);
                offsetRect(modalLayout.confirmBtn);
            }
        } else {
            modalLayout = {};
        }
        if (uiFont.atlasGeneration() == genBefore) {
            break;
        }
    }
    syncUiFontTextureIfNeeded();

    uiMesh.upload(engine, scene, uiMaterialInstance,
            std::move(vertices), std::move(indices),
            configureUiVertex,
            /*priority=*/6, /*cull=*/false,
            /*minVertexCapacity=*/16384, /*minIndexCapacity=*/24576);
    uiDirty = false;
}

void ExplorerWindow::ensureSelectedThumbVisible(const int fbWidth, const int fbHeight) {
    if (thumbFiles.empty()) {
        thumbScrollY = 0.0;
        return;
    }
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    thumbScrollY = std::clamp(thumbScrollY, 0.0, m.maxScrollY);

    const size_t selIdx = std::min(thumbSelected, thumbFiles.size() - 1);
    const ThumbTileBox box = m.tileAt(selIdx, thumbLayout.cellSize, pad);
    const double tileTop = static_cast<double>(box.y);
    const double tileBottom = static_cast<double>(box.y + box.h);
    if (tileTop - pad < thumbScrollY) {
        thumbScrollY = std::max(0.0, tileTop - pad);
    } else if (tileBottom + pad > thumbScrollY + m.gridH) {
        thumbScrollY = std::min(m.maxScrollY, tileBottom + pad - m.gridH);
    }
}

bool ExplorerWindow::allVisibleThumbsReady(const int fbWidth, const int fbHeight) const {
    if (thumbFiles.empty()) return true;
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    int firstVisibleRow = 0, lastVisibleRow = -1;
    m.visibleRowRange(thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        for (size_t idx = rowStart; idx < rowEnd; idx++) {
            if (thumbFileToSlot.find(idx) == thumbFileToSlot.end() &&
                thumbFailedIndices.find(idx) == thumbFailedIndices.end()) {
                return false;
            }
        }
    }
    return true;
}

void ExplorerWindow::preloadVisibleThumbsBeforePresent(const int fbWidth, const int fbHeight, const int maxWaitMs) {
    if (thumbFiles.empty() || thumbArrayTexture == nullptr) return;
    scheduleVisibleThumbnails(fbWidth, fbHeight);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxWaitMs);
    while (!allVisibleThumbsReady(fbWidth, fbHeight)) {
        bool uploadedBatch = false;
        while (pollAndUploadCompletedThumbs()) {
            uploadedBatch = true;
            // Flush each small batch so staging buffers submit & recycle incrementally on the GPU.
            engine->flush();
        }
        if (allVisibleThumbsReady(fbWidth, fbHeight)) break;
        if (!thumbCache.hasFastPendingWork()) break;
        if (std::chrono::steady_clock::now() >= deadline) break;
        if (!uploadedBatch) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    while (pollAndUploadCompletedThumbs()) {
        engine->flush();
    }
}

void ExplorerWindow::scheduleVisibleThumbnails(const int fbWidth, const int fbHeight) {
    if (thumbFiles.empty()) return;
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    int firstVisibleRow = 0, lastVisibleRow = -1;
    m.visibleRowRange(thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
    if (lastVisibleRow < firstVisibleRow) return;

    // Skip locking ThumbCache & waking worker threads when a 1px window resize
    // didn't change the visible tile rows, columns, folder generation, or selection.
    if (!thumbQueueDirty &&
        lastScheduledThumbGen == thumbFolderGen &&
        lastScheduledFirstRow == firstVisibleRow &&
        lastScheduledLastRow == lastVisibleRow &&
        lastScheduledCols == m.cols &&
        lastScheduledSelected == thumbSelected) {
        return;
    }
    lastScheduledThumbGen = thumbFolderGen;
    lastScheduledFirstRow = firstVisibleRow;
    lastScheduledLastRow = lastVisibleRow;
    lastScheduledCols = m.cols;
    lastScheduledSelected = thumbSelected;

    // Preload more than a full page ahead and behind so PgDn/PgUp lands on already-uploaded GPU tiles.
    const int lookaheadRows = std::max(4, m.visibleRows + 2);
    const int preFirstRow = std::max(0, firstVisibleRow - lookaheadRows);
    const int preLastRow = std::min(std::max(0, m.rows - 1), lastVisibleRow + lookaheadRows);

    std::vector<size_t> missingVisible;
    std::vector<size_t> missingLookahead;

    const bool wantFullRes = (thumbLayout.cellSize > THUMB_PACKED_CELL_THRESHOLD);
    auto inspectRow = [&](const int row, const uint64_t tick, std::vector<size_t>& outMissing, const bool upgradePacked) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        for (size_t idx = rowStart; idx < rowEnd; idx++) {
            if (const auto it = thumbFileToSlot.find(idx); it != thumbFileToSlot.end()) {
                ThumbGpuSlot& gs = thumbGpuSlots[it->second];
                gs.lastUsedTick = tick;
                if (upgradePacked && wantFullRes && gs.packedQuadrant) {
                    outMissing.push_back(idx);
                }
                continue;
            }
            if (thumbFailedIndices.find(idx) != thumbFailedIndices.end()) continue;
            outMissing.push_back(idx);
        }
    };

    // Touch lookahead rows with an earlier tick, then visible rows with the newest tick so LRU
    // eviction always preserves the visible page first, then adjacent pages. Cap lookahead to the
    // remaining GPU slots so preloading never evicts visible thumbnails.
    size_t visibleCount = 0;
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        if (rowEnd > rowStart) visibleCount += (rowEnd - rowStart);
    }
    const size_t slotBudget = wantFullRes ? THUMB_DYNAMIC_LAYERS : THUMB_DYNAMIC_SLOTS;
    size_t lookaheadBudget = (slotBudget > visibleCount + 1)
            ? (slotBudget - visibleCount - 1)
            : 0;
    const uint64_t lookaheadTick = ++thumbLruTick;
    auto inspectLookaheadRow = [&](const int row) {
        if (lookaheadBudget == 0) return;
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        const size_t rowCount = (rowEnd > rowStart) ? (rowEnd - rowStart) : 0;
        if (rowCount > lookaheadBudget) {
            lookaheadBudget = 0;
            return;
        }
        lookaheadBudget -= rowCount;
        inspectRow(row, lookaheadTick, missingLookahead, /*upgradePacked=*/false);
    };
    for (int dist = 1; dist <= lookaheadRows && lookaheadBudget > 0; dist++) {
        const int belowRow = lastVisibleRow + dist;
        if (belowRow <= preLastRow) {
            inspectLookaheadRow(belowRow);
        }
        const int aboveRow = firstVisibleRow - dist;
        if (aboveRow >= preFirstRow) {
            inspectLookaheadRow(aboveRow);
        }
    }

    const uint64_t visibleTick = ++thumbLruTick;
    // Always prioritize the currently selected thumbnail first if it hasn't finished rendering yet.
    bool selectedQueuedFirst = false;
    if (thumbSelected < thumbFiles.size()) {
        if (const auto it = thumbFileToSlot.find(thumbSelected); it != thumbFileToSlot.end()) {
            ThumbGpuSlot& gs = thumbGpuSlots[it->second];
            gs.lastUsedTick = visibleTick;
            if (wantFullRes && gs.packedQuadrant) {
                missingVisible.push_back(thumbSelected);
                selectedQueuedFirst = true;
            }
        } else if (thumbFailedIndices.find(thumbSelected) == thumbFailedIndices.end()) {
            missingVisible.push_back(thumbSelected);
            selectedQueuedFirst = true;
        }
    }
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        inspectRow(row, visibleTick, missingVisible, /*upgradePacked=*/true);
    }
    if (selectedQueuedFirst && missingVisible.size() > 1) {
        // Remove duplicate of thumbSelected if it also appeared in the visible row scan.
        missingVisible.erase(
                std::remove(missingVisible.begin() + 1, missingVisible.end(), thumbSelected),
                missingVisible.end());
    }

    missingVisible.insert(missingVisible.end(), missingLookahead.begin(), missingLookahead.end());
    thumbCache.setPriorityQueue(thumbFolderGen, missingVisible);
    thumbQueueDirty = false;
}

void ExplorerWindow::invalidateFolderThumbForDir(const std::filesystem::path& dirPath) {
    if (dirPath.empty()) return;
    // Invalidate the current folder's cached collage (and up to one parent level for nested
    // folders like Show/Season 1) on disk and in every open window's warm GPU LRU cache,
    // without recursively generating anything.
    std::filesystem::path cur = dirPath;
    for (int depth = 0; depth < 2; depth++) {
        if (cur.empty()) break;
        const std::filesystem::path parent = cur.parent_path();
        if (parent == cur) break;  // Stop at drive / filesystem root.

        ThumbGenerator::invalidateFolderThumbCache(cur);

        const std::string targetKey = utf8FromPath(cur);
        if (shared != nullptr && !targetKey.empty()) {
            for (const auto& win : shared->windows) {
                if (!win) continue;
                bool evictedActive = false;
                for (uint32_t i = 0; i < THUMB_DYNAMIC_SLOTS; i++) {
                    ThumbGpuSlot& gs = win->thumbGpuSlots[i];
                    if (!gs.occupied || gs.pathKey != targetKey) continue;
                    if (gs.folderGeneration == win->thumbFolderGen) {
                        win->thumbFileToSlot.erase(gs.fileIndex);
                        evictedActive = true;
                    }
                    gs.occupied = false;
                    gs.packedQuadrant = false;
                    gs.pathKey.clear();
                    gs.fromMediaArt = false;
                    gs.isMoviePoster = false;
                }
                if (evictedActive) {
                    win->thumbQueueDirty = true;
                    win->thumbGridDirty = true;
                    win->needsRender = true;
                }
            }
        }
        cur = parent;
    }
}

bool ExplorerWindow::pollAndUploadCompletedThumbs() {
    if (!thumbnailMode || thumbArrayTexture == nullptr) return false;
    std::vector<CompletedThumb> ready;
    ready.reserve(16);
    thumbCache.pollCompleted(ready, 16);

    std::vector<CompletedThumb> readyMedia;
    if (shared != nullptr) {
        const MediaArtMode artMode = useMoviePosters
                ? MediaArtMode::MoviePoster
                : MediaArtMode::LandscapeCard;
        readyMedia.reserve(8);
        shared->mediaArt.pollCompleted(windowId, thumbFolderGen, artMode, readyMedia, 8);
    }
    if (ready.empty() && readyMedia.empty()) return false;

    bool changed = false;
    auto uploadOne = [&](CompletedThumb& done, const bool isMediaArtUpgrade) {
        if (done.folderGeneration != thumbFolderGen) return;
        if (done.failed || done.mips.empty() ||
            done.width <= 0 || done.height <= 0 ||
            done.width > ThumbCache::MAX_THUMB_DIM || done.height > ThumbCache::MAX_THUMB_DIM) {
            if (!isMediaArtUpgrade) {
                thumbFailedIndices.insert(done.fileIndex);
                changed = true;
            }
            return;
        }

        if (!done.mediaTitle.empty() && done.fileIndex < thumbMediaOverlays.size()) {
            const std::string cleanTitle = media_art::cleanServiceTitleForDisplay(done.mediaTitle);
            if (!cleanTitle.empty()) {
                std::string cacheKey;
                if (thumbMediaOverlays[done.fileIndex].has_value()) {
                    cacheKey = thumbMediaOverlays[done.fileIndex]->cacheKey;
                } else if (done.fileIndex < thumbFiles.size() && !isThumbDirectory(done.fileIndex)) {
                    const media_art::ParsedMediaQuery q = media_art::parseMediaTitle(thumbFiles[done.fileIndex], false);
                    if (q.valid() && (q.kind == media_art::MediaQueryKind::Movie ||
                                      q.kind == media_art::MediaQueryKind::TvEpisode)) {
                        media_art::MediaOverlayInfo info;
                        info.kind = q.kind;
                        info.title = cleanTitle;
                        info.cacheKey = q.cacheKey;
                        info.year = q.year;
                        info.season = q.season;
                        info.episode = q.episode;
                        cacheKey = info.cacheKey;
                        thumbMediaOverlays[done.fileIndex] = std::move(info);
                        changed = true;
                    }
                }
                if (!cacheKey.empty()) {
                    if (shared != nullptr) {
                        shared->cacheMediaTitle(cacheKey, cleanTitle);
                    }
                    for (auto& ov : thumbMediaOverlays) {
                        if (ov.has_value() && ov->cacheKey == cacheKey && ov->title != cleanTitle) {
                            ov->title = cleanTitle;
                            changed = true;
                        }
                    }
                }
            }
        }

        const bool wantPacked = (thumbLayout.cellSize <= THUMB_PACKED_CELL_THRESHOLD) &&
                (done.mips.size() > THUMB_TEXTURE_MIP_LEVELS);
        bool usePacked = wantPacked;
        uint32_t slotIdx = 0;
        uint32_t oldSlotToRelease = UINT32_MAX;

        auto clearSlot = [&](const uint32_t idx) {
            ThumbGpuSlot& s = thumbGpuSlots[idx];
            if (s.occupied && s.folderGeneration == thumbFolderGen) {
                const auto mapIt = thumbFileToSlot.find(s.fileIndex);
                if (mapIt != thumbFileToSlot.end() && mapIt->second == idx) {
                    thumbFileToSlot.erase(mapIt);
                }
            }
            s.occupied = false;
            s.packedQuadrant = false;
            s.fromMediaArt = false;
            s.isMoviePoster = false;
            s.fileStamp = {};
            s.pathKey.clear();
        };
        auto layerIsFullMode = [&](const uint32_t layer) {
            const ThumbGpuSlot& s0 = thumbGpuSlots[ThumbGpuSlot::slotOf(layer, 0)];
            return s0.occupied && !s0.packedQuadrant;
        };
        auto layerIsEmpty = [&](const uint32_t layer) {
            for (uint32_t q = 0; q < THUMB_QUADRANTS_PER_LAYER; q++) {
                if (thumbGpuSlots[ThumbGpuSlot::slotOf(layer, q)].occupied) return false;
            }
            return true;
        };

        bool reuseExistingSlot = false;
        if (const auto existing = thumbFileToSlot.find(done.fileIndex); existing != thumbFileToSlot.end()) {
            const uint32_t curIdx = existing->second;
            const ThumbGpuSlot& cur = thumbGpuSlots[curIdx];
            if (cur.occupied && cur.folderGeneration == thumbFolderGen) {
                const bool upgradingPackedToFull = (!wantPacked && cur.packedQuadrant);
                if (cur.fromMediaArt && !upgradingPackedToFull) {
                    // Never overwrite existing media art with a late raw video frame or redundant upload.
                    if (!done.fromMediaArt || isMediaArtUpgrade) {
                        return;
                    }
                }
                if (cur.packedQuadrant == wantPacked) {
                    slotIdx = curIdx;
                    usePacked = cur.packedQuadrant;
                    reuseExistingSlot = true;
                } else if (upgradingPackedToFull) {
                    // Allocate a full 512px layer, then release the old 256px quadrant.
                    oldSlotToRelease = curIdx;
                } else {
                    // Keep the existing higher-res full layer in place.
                    slotIdx = curIdx;
                    usePacked = false;
                    reuseExistingSlot = true;
                }
            }
        }

        if (!reuseExistingSlot) {
            if (wantPacked) {
                bool foundFree = false;
                // 1. Prefer a free quadrant inside an already-packed layer (maximizes layer packing).
                for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS && !foundFree; layer++) {
                    if (layerIsFullMode(layer) || layerIsEmpty(layer)) continue;
                    for (uint32_t q = 0; q < THUMB_QUADRANTS_PER_LAYER; q++) {
                        const uint32_t cand = ThumbGpuSlot::slotOf(layer, q);
                        if (!thumbGpuSlots[cand].occupied) {
                            slotIdx = cand;
                            foundFree = true;
                            break;
                        }
                    }
                }
                // 2. Otherwise claim quadrant 0 of a completely empty layer.
                if (!foundFree) {
                    for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS; layer++) {
                        if (layerIsEmpty(layer)) {
                            slotIdx = ThumbGpuSlot::slotOf(layer, 0);
                            foundFree = true;
                            break;
                        }
                    }
                }
                // 3. Otherwise evict the oldest inactive slot (or oldest active slot).
                if (!foundFree) {
                    uint64_t oldestInactiveTick = UINT64_MAX;
                    uint32_t oldestInactiveSlot = 0;
                    bool hasInactive = false;
                    uint64_t oldestActiveTick = UINT64_MAX;
                    uint32_t oldestActiveSlot = 0;
                    for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS; layer++) {
                        const uint32_t qCount = layerIsFullMode(layer) ? 1u : THUMB_QUADRANTS_PER_LAYER;
                        for (uint32_t q = 0; q < qCount; q++) {
                            const uint32_t cand = ThumbGpuSlot::slotOf(layer, q);
                            const ThumbGpuSlot& gs = thumbGpuSlots[cand];
                            if (!gs.occupied) continue;
                            if (gs.folderGeneration != thumbFolderGen) {
                                if (gs.lastUsedTick < oldestInactiveTick) {
                                    oldestInactiveTick = gs.lastUsedTick;
                                    oldestInactiveSlot = cand;
                                    hasInactive = true;
                                }
                            } else if (gs.lastUsedTick < oldestActiveTick) {
                                oldestActiveTick = gs.lastUsedTick;
                                oldestActiveSlot = cand;
                            }
                        }
                    }
                    if (isMediaArtUpgrade && !hasInactive) {
                        return;
                    }
                    slotIdx = hasInactive ? oldestInactiveSlot : oldestActiveSlot;
                    clearSlot(slotIdx);
                }
            } else {
                // Full 512x512 layer allocation (used when cellSize > 256).
                bool foundFree = false;
                for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS; layer++) {
                    if (layerIsEmpty(layer)) {
                        slotIdx = ThumbGpuSlot::slotOf(layer, 0);
                        foundFree = true;
                        break;
                    }
                }
                if (!foundFree) {
                    uint64_t oldestInactiveLayerTick = UINT64_MAX;
                    uint32_t oldestInactiveLayer = 0;
                    bool hasInactiveLayer = false;
                    uint64_t oldestActiveLayerTick = UINT64_MAX;
                    uint32_t oldestActiveLayer = 0;
                    for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS; layer++) {
                        bool layerHasActive = false;
                        uint64_t newestInLayer = 0;
                        for (uint32_t q = 0; q < THUMB_QUADRANTS_PER_LAYER; q++) {
                            const ThumbGpuSlot& gs = thumbGpuSlots[ThumbGpuSlot::slotOf(layer, q)];
                            if (!gs.occupied) continue;
                            if (gs.folderGeneration == thumbFolderGen) layerHasActive = true;
                            newestInLayer = std::max(newestInLayer, gs.lastUsedTick);
                        }
                        if (!layerHasActive) {
                            if (newestInLayer < oldestInactiveLayerTick) {
                                oldestInactiveLayerTick = newestInLayer;
                                oldestInactiveLayer = layer;
                                hasInactiveLayer = true;
                            }
                        } else if (newestInLayer < oldestActiveLayerTick) {
                            oldestActiveLayerTick = newestInLayer;
                            oldestActiveLayer = layer;
                        }
                    }
                    if (isMediaArtUpgrade && !hasInactiveLayer) {
                        return;
                    }
                    const uint32_t evictLayer = hasInactiveLayer ? oldestInactiveLayer : oldestActiveLayer;
                    for (uint32_t q = 0; q < THUMB_QUADRANTS_PER_LAYER; q++) {
                        clearSlot(ThumbGpuSlot::slotOf(evictLayer, q));
                    }
                    slotIdx = ThumbGpuSlot::slotOf(evictLayer, 0);
                }
            }
        }

        if (oldSlotToRelease != UINT32_MAX && oldSlotToRelease != slotIdx) {
            clearSlot(oldSlotToRelease);
        }

        thumbLruTick++;
        ThumbGpuSlot& gpuSlot = thumbGpuSlots[slotIdx];
        gpuSlot.occupied = true;
        gpuSlot.packedQuadrant = usePacked;
        gpuSlot.folderGeneration = thumbFolderGen;
        gpuSlot.fileIndex = done.fileIndex;
        gpuSlot.pathKey = (done.fileIndex < thumbFiles.size()) ? utf8FromPath(thumbFiles[done.fileIndex]) : std::string{};
        gpuSlot.width = done.width;
        gpuSlot.height = done.height;
        gpuSlot.bottomIsLight = done.bottomIsLight;
        gpuSlot.isFullFrameThumb = done.isFullFrameThumb;
        gpuSlot.fromMediaArt = done.fromMediaArt || isMediaArtUpgrade;
        gpuSlot.isMoviePoster = done.isMoviePoster;
        gpuSlot.fileStamp = (done.fileIndex < thumbFiles.size() && !isThumbDirectory(done.fileIndex))
                ? file_utils::readFileStamp(thumbFiles[done.fileIndex])
                : file_utils::FileStamp{};
        gpuSlot.lastUsedTick = thumbLruTick;
        thumbFileToSlot[done.fileIndex] = slotIdx;
        thumbFailedIndices.erase(done.fileIndex);

        if (done.colorMask != 0 && shared != nullptr && !gpuSlot.pathKey.empty()) {
            shared->cacheColorMask(gpuSlot.pathKey, done.colorMask);
        }
        if (done.isFullFrameThumb && done.width > 0 && done.height > 0) {
            const float ar = std::clamp(
                    static_cast<float>(done.width) / static_cast<float>(done.height), 0.45f, 2.8f);
            if (shared != nullptr && !gpuSlot.pathKey.empty()) {
                shared->cacheAspectRatio(gpuSlot.pathKey, ar);
            }
            if (done.fileIndex < thumbAspectRatios.size() &&
                std::abs(thumbAspectRatios[done.fileIndex] - ar) > 0.02f) {
                thumbAspectRatios[done.fileIndex] = ar;
                thumbAspectGen++;
                cachedGalleryValid = false;
            }
        }

        const uint32_t gpuLayer = ThumbGpuSlot::layerOf(slotIdx);
        const uint32_t quad = ThumbGpuSlot::quadOf(slotIdx);
        const uint32_t baseOffX = usePacked ? static_cast<uint32_t>(ThumbGpuSlot::quadOriginX(quad)) : 0u;
        const uint32_t baseOffY = usePacked ? static_cast<uint32_t>(ThumbGpuSlot::quadOriginY(quad)) : 0u;
        const uint8_t srcMipOffset = usePacked ? 1u : 0u;
        for (uint8_t level = 0; level < THUMB_TEXTURE_MIP_LEVELS; level++) {
            const size_t srcIdx = static_cast<size_t>(level) + srcMipOffset;
            if (srcIdx >= done.mips.size()) break;
            ThumbMipLevel& m = done.mips[srcIdx];
            if (m.width <= 0 || m.height <= 0 || m.rgba.empty()) continue;
            thumbArrayTexture->setImage(*engine, level,
                    baseOffX >> level, baseOffY >> level, gpuLayer,
                    static_cast<uint32_t>(m.width), static_cast<uint32_t>(m.height), 1,
                    pixelBufferFromVector(std::move(m.rgba),
                            filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
        }
        if ((done.freshlyGenerated || isMediaArtUpgrade) &&
            folderThumbInvalidatedGen != thumbFolderGen) {
            folderThumbInvalidatedGen = thumbFolderGen;
            invalidateFolderThumbForDir(activeFolderPath());
        }
        changed = true;
    };

    for (CompletedThumb& done : ready) {
        uploadOne(done, false);
    }
    for (CompletedThumb& done : readyMedia) {
        uploadOne(done, true);
    }
    return changed;
}

void ExplorerWindow::stopVideoPreview() {
    if (shared != nullptr) {
        shared->flushAudioHoverVolumeIfDue(/*force=*/true);
    }
    const bool wasVisual = videoPreviewActive && videoPreviewHasFrame;
    if (hoverPreviewStream) {
        hoverPreviewStream->stop();
        hoverPreviewStream.reset();
    }
    videoPreviewPending = false;
    videoPreviewActive = false;
    videoPreviewHasFrame = false;
    videoPreviewIsAudio = false;
    videoPreviewFileIndex = SIZE_MAX;
    videoPreviewPath.clear();
    videoPreviewW = 0;
    videoPreviewH = 0;
    if (wasVisual) {
        thumbGridDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::updateVideoHoverTarget(const int hitIndex) {
    if (!thumbnailMode || modalActive || openDropdown != ExplorerDropdownKind::None ||
        contextMenu.isOpen() ||
        tabDragging || tearOffDragActive ||
        navSplitterDragging || navScrollbarDragging || gridScrollbarDragging ||
        hitIndex < 0) {
        if (videoPreviewPending || videoPreviewActive) {
            stopVideoPreview();
        }
        return;
    }
    int curSX = 0, curSY = 0;
    if (!platform::cursorScreenPos(curSX, curSY) ||
        !windowHost.isSlotTopmostAtScreenPoint(activeSlot, curSX, curSY)) {
        if (videoPreviewPending || videoPreviewActive) {
            stopVideoPreview();
        }
        return;
    }
    const size_t idx = static_cast<size_t>(hitIndex);
    if (idx >= thumbFiles.size() || isThumbDirectory(idx)) {
        if (videoPreviewPending || videoPreviewActive) {
            stopVideoPreview();
        }
        return;
    }
    const bool isVid = isSupportedVideoExtension(thumbFiles[idx]);
    const bool isAud = !isVid && isSupportedAudioExtension(thumbFiles[idx]);
    if (!isVid && !isAud) {
        if (videoPreviewPending || videoPreviewActive) {
            stopVideoPreview();
        }
        return;
    }
    // Don't start video hover playback on tiles currently showing a vertical movie/show poster.
    // Non-movie videos (including generated clips with their own embedded frame) keep playing on hover.
    if (isVid && useMoviePosters) {
        if (const auto slotIt = thumbFileToSlot.find(idx); slotIt != thumbFileToSlot.end()) {
            const ThumbGpuSlot& gs = thumbGpuSlots[slotIt->second];
            if (gs.occupied && gs.folderGeneration == thumbFolderGen && gs.isMoviePoster) {
                if (videoPreviewPending || videoPreviewActive) {
                    stopVideoPreview();
                }
                return;
            }
        }
    }
    // Only play audible audio previews while the epsydo window is focused.
    if (isAud && (activeWindow() == nullptr ||
            glfwGetWindowAttrib(activeWindow(), GLFW_FOCUSED) != GLFW_TRUE)) {
        if (videoPreviewPending || videoPreviewActive) {
            stopVideoPreview();
        }
        return;
    }
    if ((videoPreviewPending || videoPreviewActive) &&
        videoPreviewFileIndex == idx &&
        videoPreviewPath == thumbFiles[idx]) {
        return;
    }
    stopVideoPreview();
    videoPreviewPending = true;
    videoPreviewIsAudio = isAud;
    videoPreviewFileIndex = idx;
    videoPreviewPath = thumbFiles[idx];
    videoHoverStartTime = std::chrono::steady_clock::now();
}

void ExplorerWindow::tickVideoPreview() {
    if (shared != nullptr) {
        shared->flushAudioHoverVolumeIfDue(/*force=*/false);
    }
    if (!thumbnailMode || modalActive || openDropdown != ExplorerDropdownKind::None ||
        tabDragging || tearOffDragActive ||
        navSplitterDragging || navScrollbarDragging || gridScrollbarDragging) {
        if (videoPreviewPending || videoPreviewActive) {
            stopVideoPreview();
        }
        return;
    }
    if (videoPreviewPending || videoPreviewActive) {
        int curSX = 0, curSY = 0, curCX = 0, curCY = 0;
        if (!platform::cursorScreenPos(curSX, curSY) ||
            !windowHost.isSlotTopmostAtScreenPoint(activeSlot, curSX, curSY) ||
            !windowHost.screenToClient(activeSlot, curSX, curSY, curCX, curCY)) {
            stopVideoPreview();
            return;
        }
        const ExplorerHitResult uiHit = hitTestExplorerUi(
                explorerRegions, explorerState, static_cast<float>(curCX), static_cast<float>(curCY));
        const int hit = (uiHit.action == ExplorerActionId::GridArea) ? hitTestThumbnail(curCX, curCY) : -1;
        updateVideoHoverTarget(hit);
        if (!videoPreviewPending && !videoPreviewActive) {
            return;
        }
    }

    if (videoPreviewPending) {
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - videoHoverStartTime).count();
        const int64_t dwellMs = videoPreviewIsAudio ? 220 : 180;
        if (elapsedMs < dwellMs) return;

        bool started = false;
        if (videoPreviewIsAudio) {
            auto stream = std::make_unique<media::AudioPreviewStream>();
            const float vol01 = (shared != nullptr)
                    ? (static_cast<float>(shared->audioHoverVolume) / 100.0f)
                    : (static_cast<float>(SettingsConfig::kDefaultAudioHoverVolume) / 100.0f);
            if (stream->start(videoPreviewPath, /*frameDim=*/384, /*fps=*/30, vol01)) {
                hoverPreviewStream = std::move(stream);
                started = true;
            }
        } else {
            const int maxDim = ThumbCache::MAX_THUMB_DIM;
            int targetW = maxDim & ~1;
            int targetH = std::max(32, ((maxDim * 9) / 16) & ~1);
            if (const auto slotIt = thumbFileToSlot.find(videoPreviewFileIndex); slotIt != thumbFileToSlot.end()) {
                const ThumbGpuSlot& gs = thumbGpuSlots[slotIt->second];
                if (gs.isFullFrameThumb && gs.width > 0 && gs.height > 0) {
                    const double scale = std::min(1.0,
                            static_cast<double>(maxDim) / static_cast<double>(std::max(gs.width, gs.height)));
                    targetW = std::clamp(static_cast<int>(std::lround(gs.width * scale)) & ~1, 32, ThumbCache::MAX_THUMB_DIM);
                    targetH = std::clamp(static_cast<int>(std::lround(gs.height * scale)) & ~1, 32, ThumbCache::MAX_THUMB_DIM);
                }
            }
            auto stream = std::make_unique<media::VideoPreviewStream>();
            if (stream->start(videoPreviewPath, targetW, targetH, 24)) {
                hoverPreviewStream = std::move(stream);
                started = true;
            }
        }
        if (started) {
            videoPreviewPending = false;
            videoPreviewActive = true;
            videoPreviewHasFrame = false;
        } else {
            stopVideoPreview();
        }
        return;
    }

    if (videoPreviewActive) {
        if (!hoverPreviewStream) {
            stopVideoPreview();
            return;
        }
        int fw = 0, fh = 0;
        if (hoverPreviewStream->takeLatestFrame(videoPreviewFrameScratch, fw, fh)) {
            if (thumbArrayTexture != nullptr &&
                fw > 0 && fh > 0 &&
                fw <= ThumbCache::MAX_THUMB_DIM && fh <= ThumbCache::MAX_THUMB_DIM) {
                auto mips = ThumbCache::buildMipChain(
                        videoPreviewFrameScratch.data(), fw, fh,
                        /*opaqueEdgeClamp=*/!videoPreviewIsAudio);
                const size_t uploadLevels = std::min<size_t>(mips.size(), THUMB_TEXTURE_MIP_LEVELS);
                for (uint8_t level = 0; level < uploadLevels; level++) {
                    ThumbMipLevel& m = mips[level];
                    if (m.width <= 0 || m.height <= 0 || m.rgba.empty()) continue;
                    thumbArrayTexture->setImage(*engine, level,
                            0, 0, THUMB_VIDEO_PREVIEW_LAYER,
                            static_cast<uint32_t>(m.width), static_cast<uint32_t>(m.height), 1,
                            pixelBufferFromVector(std::move(m.rgba),
                                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
                }
                if (!videoPreviewHasFrame || videoPreviewW != fw || videoPreviewH != fh) {
                    videoPreviewHasFrame = true;
                    videoPreviewW = fw;
                    videoPreviewH = fh;
                    thumbGridDirty = true;
                }
                needsRender = true;
            }
        } else if (!hoverPreviewStream->isRunning()) {
            stopVideoPreview();
        }
    }
}

void ExplorerWindow::scrollNavToThumbTop(const float desiredThumbY0) {
    const UiRect& tr = explorerRegions.navScrollbarTrack;
    const UiRect& th = explorerRegions.navScrollbarThumb;
    if (!tr.valid() || !th.valid() || explorerRegions.navMaxScrollY <= 0.0f) return;
    const float travel = std::max(1.0f, tr.height() - th.height());
    const float frac = std::clamp((desiredThumbY0 - tr.y0) / travel, 0.0f, 1.0f);
    const float next = frac * explorerRegions.navMaxScrollY;
    if (std::abs(next - navScrollY) > 0.1f) {
        navScrollY = next;
        uiDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::scrollGridToThumbTop(const float desiredThumbY0) {
    const UiRect& tr = explorerRegions.gridScrollbarTrack;
    const UiRect& th = explorerRegions.gridScrollbarThumb;
    if (!tr.valid() || !th.valid() || explorerState.gridMaxScrollY <= 0.0) return;
    const float travel = std::max(1.0f, tr.height() - th.height());
    const double frac = std::clamp(static_cast<double>(desiredThumbY0 - tr.y0) / static_cast<double>(travel), 0.0, 1.0);
    const double next = frac * explorerState.gridMaxScrollY;
    if (std::abs(next - thumbScrollY) > 0.1) {
        thumbScrollY = next;
        thumbQueueDirty = true;
        thumbGridDirty = true;
        uiDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::rebuildThumbGridMesh(const int fbWidth, const int fbHeight) {
    if (thumbArrayTexture == nullptr) return;
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    thumbScrollY = std::clamp(thumbScrollY, 0.0, m.maxScrollY);
    currentVisibleCaptions.clear();
    currentVisibleTvOverlays.clear();
    currentSelectedTiles.clear();

    std::vector<ThumbVertex> vertices;
    std::vector<uint32_t> indices;

    const float clipX0 = static_cast<float>(m.gridX);
    const float clipY0 = static_cast<float>(m.gridY);
    const float clipX1 = static_cast<float>(m.gridX + m.gridW);
    const float clipY1 = static_cast<float>(m.gridY + m.gridH);

    const auto appendQuad = [&](
            float x0, float y0, float x1, float y1,
            const float r, const float g, const float b,
            float u0, float v0, float u1, float v1,
            const float layer, const float textured, const bool clipToGrid = true) {
        if (x1 <= x0 || y1 <= y0) return;
        if (clipToGrid) {
            if (x1 <= clipX0 || x0 >= clipX1 || y1 <= clipY0 || y0 >= clipY1) return;
            const float w = x1 - x0;
            const float h = y1 - y0;
            if (x0 < clipX0) { u0 += (clipX0 - x0) / w * (u1 - u0); x0 = clipX0; }
            if (x1 > clipX1) { u1 -= (x1 - clipX1) / w * (u1 - u0); x1 = clipX1; }
            if (y0 < clipY0) { v0 += (clipY0 - y0) / h * (v1 - v0); y0 = clipY0; }
            if (y1 > clipY1) { v1 -= (y1 - clipY1) / h * (v1 - v0); y1 = clipY1; }
            if (x1 <= x0 || y1 <= y0) return;
        }
        const float ndcX0 = (x0 / static_cast<float>(m.fbWidth)) * 2.0f - 1.0f;
        const float ndcX1 = (x1 / static_cast<float>(m.fbWidth)) * 2.0f - 1.0f;
        const float ndcY0 = 1.0f - (y0 / static_cast<float>(m.fbHeight)) * 2.0f;
        const float ndcY1 = 1.0f - (y1 / static_cast<float>(m.fbHeight)) * 2.0f;

        const auto base = static_cast<uint32_t>(vertices.size());
        vertices.push_back({ndcX0, ndcY0, 0.0f, r, g, b, 1.0f, u0, v0, layer, textured});
        vertices.push_back({ndcX1, ndcY0, 0.0f, r, g, b, 1.0f, u1, v0, layer, textured});
        vertices.push_back({ndcX1, ndcY1, 0.0f, r, g, b, 1.0f, u1, v1, layer, textured});
        vertices.push_back({ndcX0, ndcY1, 0.0f, r, g, b, 1.0f, u0, v1, layer, textured});
        indices.push_back(base + 0);
        indices.push_back(base + 1);
        indices.push_back(base + 2);
        indices.push_back(base + 0);
        indices.push_back(base + 2);
        indices.push_back(base + 3);
    };

    // Theme-matched content backdrop across the grid pane.
    const float bgR = explorerTheme.contentBg.rf();
    const float bgG = explorerTheme.contentBg.gf();
    const float bgB = explorerTheme.contentBg.bf();
    appendQuad(0.0f, 0.0f, static_cast<float>(m.fbWidth), static_cast<float>(m.fbHeight),
            bgR, bgG, bgB, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, false);

    std::vector<UiRect>& selectedRects = currentSelectedTiles;
    UiRect focusRect;  // Only set when the focused item is not selected.
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;

    if (!thumbFiles.empty()) {
        int firstRow = 0, lastRow = -1;
        m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);

        const float invAtlas = 1.0f / static_cast<float>(ThumbCache::MAX_THUMB_DIM);

        for (int row = firstRow; row <= lastRow; row++) {
            size_t rowStart = 0, rowEnd = 0;
            m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);

            for (size_t idx = rowStart; idx < rowEnd; idx++) {
                const ThumbTileBox box = m.tileAt(idx, thumbLayout.cellSize, pad);
                const float cellX = box.x;
                const float cellY = static_cast<float>(m.gridY) + box.y - static_cast<float>(thumbScrollY);
                const float cellW = box.w;
                const float cellH = box.h;

                const UiRect cellRect{cellX, cellY, cellX + cellW, cellY + cellH};
                if (thumbSelection.contains(thumbFiles[idx])) {
                    selectedRects.push_back(cellRect);
                } else if (idx == thumbSelected) {
                    focusRect = cellRect;
                }

                const bool failed = thumbFailedIndices.find(idx) != thumbFailedIndices.end();
                const auto slotIt = thumbFileToSlot.find(idx);
                const bool loaded = (slotIt != thumbFileToSlot.end());
                const bool useVideoPreview = (videoPreviewActive && videoPreviewHasFrame &&
                        idx == videoPreviewFileIndex && videoPreviewW > 0 && videoPreviewH > 0);
                const bool isNonImage = isThumbDirectory(idx) || !FolderIndex::isSupportedImageExtension(thumbFiles[idx]);
                bool bottomLight = !explorerTheme.darkMode;

                if (!loaded && !useVideoPreview) {
                    const float phLayer = static_cast<float>(failed ? THUMB_FAILED_LAYER : THUMB_LOADING_LAYER);
                    const float drawS = std::min(cellW, cellH);
                    const float drawX = cellX + (cellW - drawS) * 0.5f;
                    const float drawY = cellY + (cellH - drawS) * 0.5f;
                    const float u0 = 0.5f * invAtlas;
                    const float v0 = 0.5f * invAtlas;
                    const float u1 = (static_cast<float>(ThumbCache::MAX_THUMB_DIM) - 0.5f) * invAtlas;
                    const float v1 = u1;
                    appendQuad(
                            drawX, drawY, drawX + drawS, drawY + drawS,
                            1.0f, 1.0f, 1.0f,
                            u0, v0, u1, v1,
                            phLayer, 1.0f);
                    bottomLight = !explorerTheme.darkMode;
                }

                if (loaded || useVideoPreview) {
                    const uint32_t slotIdx = useVideoPreview ? 0u : slotIt->second;
                    const uint32_t gpuLayer = useVideoPreview
                            ? THUMB_VIDEO_PREVIEW_LAYER
                            : ThumbGpuSlot::layerOf(slotIdx);
                    const bool isPacked = !useVideoPreview && thumbGpuSlots[slotIdx].packedQuadrant;
                    const float originX = isPacked
                            ? static_cast<float>(ThumbGpuSlot::quadOriginX(ThumbGpuSlot::quadOf(slotIdx)))
                            : 0.0f;
                    const float originY = isPacked
                            ? static_cast<float>(ThumbGpuSlot::quadOriginY(ThumbGpuSlot::quadOf(slotIdx)))
                            : 0.0f;
                    const int srcW = useVideoPreview ? videoPreviewW : thumbGpuSlots[slotIdx].width;
                    const int srcH = useVideoPreview ? videoPreviewH : thumbGpuSlots[slotIdx].height;
                    const bool isSlotFullFrame = useVideoPreview ? !videoPreviewIsAudio : thumbGpuSlots[slotIdx].isFullFrameThumb;
                    const bool slotBottomIsLight = loaded ? thumbGpuSlots[slotIt->second].bottomIsLight : false;
                    bottomLight = !explorerTheme.darkMode;
                    if (srcW > 0 && srcH > 0) {
                        const float texW = isPacked ? (static_cast<float>(srcW) * 0.5f) : static_cast<float>(srcW);
                        const float texH = isPacked ? (static_cast<float>(srcH) * 0.5f) : static_cast<float>(srcH);
                        const float uvInset = isPacked ? 1.5f : 0.5f;
                        const float minU = std::min(uvInset, texW * 0.5f);
                        const float minV = std::min(uvInset, texH * 0.5f);
                        const float maxU = std::max(minU, texW - uvInset);
                        const float maxV = std::max(minV, texH - uvInset);
                        float drawX = 0.0f;
                        float drawY = 0.0f;
                        float drawW = 0.0f;
                        float drawH = 0.0f;
                        float u0 = 0.0f;
                        float v0 = 0.0f;
                        float u1 = 0.0f;
                        float v1 = 0.0f;

                        // In Justified Gallery mode, full-frame images, videos, & folder collages match their
                        // tile's exact bounds edge-to-edge. In Uniform Grid mode, cover-crop cleanly to square.
                        const bool isDirTile = isThumbDirectory(idx);
                        const bool isFullFrameMedia = (!isNonImage || isSlotFullFrame || isDirTile);
                        if (m.galleryMode && isFullFrameMedia) {
                            drawW = cellW;
                            drawH = cellH;
                            drawX = cellX;
                            drawY = cellY;
                            // Center-crop minimally if tile aspect differs slightly (e.g. clamped panorama).
                            const float tileAr = cellW / std::max(1.0f, cellH);
                            const float texAr = texW / std::max(1.0f, texH);
                            float cropW = texW;
                            float cropH = texH;
                            if (texAr > tileAr * 1.01f) {
                                cropW = texH * tileAr;
                            } else if (texAr < tileAr * 0.99f) {
                                cropH = texW / tileAr;
                            }
                            const float cropX0 = (texW - cropW) * 0.5f;
                            const float cropY0 = (texH - cropH) * 0.5f;
                            u0 = (originX + std::clamp(cropX0, minU, maxU)) * invAtlas;
                            v0 = (originY + std::clamp(cropY0, minV, maxV)) * invAtlas;
                            u1 = (originX + std::clamp(cropX0 + cropW, minU, maxU)) * invAtlas;
                            v1 = (originY + std::clamp(cropY0 + cropH, minV, maxV)) * invAtlas;
                        } else if (isFullFrameMedia) {
                            drawW = cellW;
                            drawH = cellH;
                            drawX = cellX;
                            drawY = cellY;

                            const float side = std::min(texW, texH);
                            const float cropX0 = (texW - side) * 0.5f;
                            const float cropY0 = (texH - side) * 0.5f;
                            u0 = (originX + std::clamp(cropX0, minU, maxU)) * invAtlas;
                            v0 = (originY + std::clamp(cropY0, minV, maxV)) * invAtlas;
                            u1 = (originX + std::clamp(cropX0 + side, minU, maxU)) * invAtlas;
                            v1 = (originY + std::clamp(cropY0 + side, minV, maxV)) * invAtlas;
                        } else {
                            const bool isAudioTile =
                                    !isDirTile && isSupportedAudioExtension(thumbFiles[idx]);
                            const bool fillTile = isSlotFullFrame || isAudioTile;
                            const float iconScale = fillTile ? 1.0f : 0.72f;
                            const float boxMaxW = cellW * iconScale;
                            const float boxMaxH = cellH * iconScale;
                            const double scale = std::min(
                                    static_cast<double>(boxMaxW) / static_cast<double>(srcW),
                                    static_cast<double>(boxMaxH) / static_cast<double>(srcH));
                            drawW = static_cast<float>(srcW * scale);
                            drawH = static_cast<float>(srcH * scale);
                            drawX = cellX + (cellW - drawW) * 0.5f;
                            drawY = cellY + (cellH - drawH) * 0.5f - (!fillTile ? 6.0f : 0.0f);
                            u0 = (originX + minU) * invAtlas;
                            v0 = (originY + minV) * invAtlas;
                            u1 = (originX + maxU) * invAtlas;
                            v1 = (originY + maxV) * invAtlas;
                        }

                        // Only flip caption text contrast based on thumbnail brightness when the
                        // drawn graphic actually reaches behind the bottom caption strip.
                        const float captionTopY = cellY + cellH - 24.0f;
                        if (isFullFrameMedia || (drawY + drawH) > captionTopY) {
                            bottomLight = slotBottomIsLight;
                        }

                        appendQuad(
                                drawX, drawY, drawX + drawW, drawY + drawH,
                                1.0f, 1.0f, 1.0f,
                                u0, v0, u1, v1,
                                static_cast<float>(gpuLayer), 1.0f);
                    }
                }

                if (thumbCaptionsVisible) {
                    currentVisibleCaptions.push_back({
                        cellX,
                        cellY,
                        cellX + cellW,
                        cellY + cellH,
                        cachedThumbFilenameUtf8(idx),
                        bottomLight
                    });
                }

                if (idx < thumbMediaOverlays.size() && thumbMediaOverlays[idx].has_value() && !useVideoPreview) {
                    const bool isSlotMoviePoster = loaded && thumbGpuSlots[slotIt->second].isMoviePoster;
                    const bool isSlotMediaArt = loaded && thumbGpuSlots[slotIt->second].fromMediaArt;
                    const media_art::MediaOverlayInfo& mediaOv = *thumbMediaOverlays[idx];
                    const bool isNonWidePersonalClip =
                            (mediaOv.kind == media_art::MediaQueryKind::Movie) &&
                            loaded && !isSlotMediaArt &&
                            thumbGpuSlots[slotIt->second].width > 0 &&
                            thumbGpuSlots[slotIt->second].height > 0 &&
                            (static_cast<float>(thumbGpuSlots[slotIt->second].width) /
                             static_cast<float>(thumbGpuSlots[slotIt->second].height)) < 1.25f;
                    if (!isSlotMoviePoster && !isNonWidePersonalClip && (!useMoviePosters || loaded)) {
                        std::string subLong;
                        std::string subShort;
                        if (mediaOv.kind == media_art::MediaQueryKind::TvEpisode) {
                            if (mediaOv.season.has_value() && mediaOv.episode.has_value()) {
                                char shortBuf[32];
                                std::snprintf(shortBuf, sizeof(shortBuf), "S%02d \xC2\xB7 E%02d",
                                        *mediaOv.season, *mediaOv.episode);
                                subLong = "Season " + std::to_string(*mediaOv.season) +
                                        " \xC2\xB7 Episode " + std::to_string(*mediaOv.episode);
                                subShort = shortBuf;
                            } else if (mediaOv.season.has_value()) {
                                char shortBuf[24];
                                std::snprintf(shortBuf, sizeof(shortBuf), "S%02d", *mediaOv.season);
                                subLong = "Season " + std::to_string(*mediaOv.season);
                                subShort = shortBuf;
                            }
                        } else if (mediaOv.kind == media_art::MediaQueryKind::Movie && mediaOv.year.has_value()) {
                            subLong = std::to_string(*mediaOv.year);
                            subShort = subLong;
                        }
                        ExplorerTileTvOverlay tvOv;
                        tvOv.x0 = cellX;
                        tvOv.y0 = cellY;
                        tvOv.x1 = cellX + cellW;
                        tvOv.y1 = cellY + cellH;
                        tvOv.title = mediaOv.title;
                        tvOv.subtitleLong = std::move(subLong);
                        tvOv.subtitleShort = std::move(subShort);
                        tvOv.hasCornerPoster = isSlotMediaArt;
                        tvOv.isSelectedMulti = (thumbSelection.size() > 1 && thumbSelection.contains(thumbFiles[idx]));
                        tvOv.isStarred = (!isThumbDirectory(idx) && favorites.contains(thumbFiles[idx]));
                        currentVisibleTvOverlays.push_back(std::move(tvOv));
                    }
                }
            }
        }
    }

    // Outlines: the Windows accent color around selected items, and a thin gray one around the focused item
    // when it is not selected. They get thicker when several items are selected.
    const auto appendOutline = [&](const UiRect& r, const float b, const ThemeColor c) {
        appendQuad(r.x0 - b, r.y0 - b, r.x1 + b, r.y0, c.rf(), c.gf(), c.bf(), 0, 0, 0, 0, 0, 0);
        appendQuad(r.x0 - b, r.y1, r.x1 + b, r.y1 + b, c.rf(), c.gf(), c.bf(), 0, 0, 0, 0, 0, 0);
        appendQuad(r.x0 - b, r.y0, r.x0, r.y1, c.rf(), c.gf(), c.bf(), 0, 0, 0, 0, 0, 0);
        appendQuad(r.x1, r.y0, r.x1 + b, r.y1, c.rf(), c.gf(), c.bf(), 0, 0, 0, 0, 0, 0);
    };
    if (thumbLayout.thumbBorder > 0) {
        const float b = std::max(static_cast<float>(thumbLayout.thumbBorder),
                (thumbSelection.size() > 1) ? 3.0f : (explorerChromeVisible ? 2.0f : 1.0f));
        for (const UiRect& r : selectedRects) appendOutline(r, b, explorerTheme.accent);
        if (focusRect.valid()) appendOutline(focusRect, 1.0f, explorerTheme.textSecondary);
    }

    // Main grid scrollbar is rendered in buildExplorerUiMesh() with slim Win11 Fluent styling & arrows.

    thumbGridMesh.upload(engine, scene, thumbMaterialInstance,
            std::move(vertices), std::move(indices),
            configureThumbVertex,
            /*priority=*/4, /*cull=*/false,
            /*minVertexCapacity=*/4096, /*minIndexCapacity=*/6144,
            DynamicRenderableMesh<ThumbVertex, uint32_t>::defaultUnitBounds(),
            /*addToScene=*/thumbnailMode);

    thumbGridDirty = false;
    starDirty = true;
    uiDirty = true;
}

bool ExplorerWindow::filenameMatchesQuery(const std::filesystem::path& p, const std::string& lowerQuery) {
    if (lowerQuery.empty()) return true;
    std::string name = utf8FromPath(p.filename());
    for (char& ch : name) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return name.find(lowerQuery) != std::string::npos;
}

bool ExplorerWindow::isAnimatedCandidateExtension(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return ext == ".gif" || ext == ".webp";
}

void ExplorerWindow::cancelAsyncFilterJob() {
    if (asyncFilterJob != nullptr) {
        asyncFilterJob->cancel.store(true, std::memory_order_relaxed);
        asyncFilterJob.reset();
    }
}

void ExplorerWindow::pollAsyncFilterJob() {
    if (asyncFilterJob == nullptr || shared == nullptr) return;
    std::vector<std::pair<std::string, uint16_t>> colors;
    std::vector<std::pair<std::string, float>> aspects;
    {
        const std::lock_guard<std::mutex> lock(asyncFilterJob->mutex);
        colors.swap(asyncFilterJob->colorResults);
        aspects.swap(asyncFilterJob->aspectResults);
    }

    bool anyNew = false;
    for (const auto& [key, mask] : colors) {
        shared->cacheColorMask(key, mask);
        anyNew = true;
    }
    for (const auto& [key, ar] : aspects) {
        shared->cacheAspectRatio(key, ar);
        anyNew = true;
    }
    if (anyNew) {
        asyncFilterJob->dirtySinceRefresh = true;
    }

    const bool finished = asyncFilterJob->done.load(std::memory_order_acquire);
    const auto now = std::chrono::steady_clock::now();
    const bool dueRefresh = asyncFilterJob->dirtySinceRefresh &&
            (finished || (now - asyncFilterJob->lastRefresh) >= std::chrono::milliseconds(120));
    if (dueRefresh) {
        asyncFilterJob->dirtySinceRefresh = false;
        asyncFilterJob->lastRefresh = now;
        if (thumbnailMode && (thumbFilterColor != 0 || thumbFilterOrient != ExplorerOrientationFilter::Any)) {
            applyActiveFiltersAndRefresh(/*resetScroll=*/false);
        }
    }
    if (finished) {
        asyncFilterJob.reset();
    }
}

void ExplorerWindow::ensureOrientationsCachedForFolder() {
    if (shared == nullptr) return;
    cancelAsyncFilterJob();
    const std::vector<std::filesystem::path> imgs = folderIndex.allFiles();
    std::vector<std::filesystem::path> missing;
    missing.reserve(imgs.size());
    for (const auto& p : imgs) {
        const std::string key = utf8FromPath(p);
        if (shared->aspectRatioCache.find(key) == shared->aspectRatioCache.end()) {
            missing.push_back(p);
        }
    }
    if (missing.empty()) return;

    auto job = std::make_unique<AsyncFilterJob>();
    job->lastRefresh = std::chrono::steady_clock::now();
    AsyncFilterJob* raw = job.get();
    job->worker = std::thread([raw, files = std::move(missing)]() {
        platform::setCurrentThreadLowPriority();
        for (const auto& p : files) {
            if (raw->cancel.load(std::memory_order_relaxed)) break;
            int w = 0, h = 0, ch = 0;
            if (probeImageDimensions(p, w, h, ch) && w > 0 && h > 0) {
                const float ar = std::clamp(
                        static_cast<float>(w) / static_cast<float>(h), 0.45f, 2.8f);
                const std::lock_guard<std::mutex> lock(raw->mutex);
                raw->aspectResults.emplace_back(utf8FromPath(p), ar);
            }
        }
        raw->done.store(true, std::memory_order_release);
    });
    asyncFilterJob = std::move(job);
}

void ExplorerWindow::ensureColorMasksCachedForFolder() {
    if (shared == nullptr) return;
    cancelAsyncFilterJob();
    const std::vector<std::filesystem::path> imgs = folderIndex.allFiles();
    std::vector<std::filesystem::path> missing;
    missing.reserve(imgs.size());
    for (const auto& p : imgs) {
        const std::string key = utf8FromPath(p);
        if (shared->colorMaskCache.find(key) == shared->colorMaskCache.end()) {
            missing.push_back(p);
        }
    }
    if (missing.empty()) return;

    auto job = std::make_unique<AsyncFilterJob>();
    job->lastRefresh = std::chrono::steady_clock::now();
    AsyncFilterJob* raw = job.get();
    job->worker = std::thread([raw, files = std::move(missing)]() {
        platform::setCurrentThreadLowPriority();
        for (const auto& p : files) {
            if (raw->cancel.load(std::memory_order_relaxed)) break;
            LoadedImage img;
            const std::filesystem::path tp = ThumbCache::cachePathFor(p);
            if (ThumbGenerator::isThumbCacheFresh(tp, p)) {
                img = decodeImageFile(tp);
            }
            if (img.pixels == nullptr) {
                if (raw->cancel.load(std::memory_order_relaxed)) break;
                img = decodeImageFile(p);
            }
            if (img.pixels != nullptr && img.width > 0 && img.height > 0) {
                const uint16_t mask = computeDominantColorMask(img.pixels, img.width, img.height);
                const std::lock_guard<std::mutex> lock(raw->mutex);
                raw->colorResults.emplace_back(utf8FromPath(p), mask);
            }
        }
        raw->done.store(true, std::memory_order_release);
    });
    asyncFilterJob = std::move(job);
}

void ExplorerWindow::applyActiveFiltersAndRefresh(const bool resetScroll) {
    if (!thumbnailMode) return;
    const std::filesystem::path focusPath = focusedThumbPath();
    syncThumbFilesFromFolderIndex(
            focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
    if (resetScroll) thumbScrollY = 0.0;
    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::clearAllFilters(const bool refresh) {
    cancelAsyncFilterJob();
    const bool hadAny = !searchInput.text.empty() || searchFocused || thumbFavoritesOnly ||
            thumbFilterType != ExplorerFilterType::All ||
            thumbFilterOrient != ExplorerOrientationFilter::Any ||
            thumbFilterColor != 0 ||
            similarReviewActive;
    searchInput.text.clear();
    searchInput.caretByte = 0;
    searchInput.selAnchorByte = 0;
    searchFocused = false;
    searchDragSelecting = false;
    thumbFavoritesOnly = false;
    thumbFilterType = ExplorerFilterType::All;
    thumbFilterOrient = ExplorerOrientationFilter::Any;
    thumbFilterColor = 0;
    similarReviewActive = false;
    similarGroupedPaths.clear();
    similarGroupCount = 0;
    if (hadAny && refresh && thumbnailMode) {
        applyActiveFiltersAndRefresh(true);
    }
}

void ExplorerWindow::populateThumbMediaOverlays() {
    thumbMediaOverlays.clear();
    thumbMediaOverlays.resize(thumbFiles.size());
    std::unordered_map<std::string, std::optional<std::string>> folderTitleDiskChecks;
    for (size_t newIdx = thumbDirCount; newIdx < thumbFiles.size(); newIdx++) {
        const media_art::ParsedMediaQuery q = media_art::interrogateVideoMedia(thumbFiles[newIdx], /*isDirectory=*/false);
        if (!q.valid() || (q.kind != media_art::MediaQueryKind::TvEpisode &&
                           q.kind != media_art::MediaQueryKind::Movie)) {
            continue;
        }
        std::optional<std::string> officialTitle;
        if (shared != nullptr) {
            if (const auto tit = shared->mediaTitleCache.find(q.cacheKey);
                tit != shared->mediaTitleCache.end() && !tit->second.empty()) {
                officialTitle = tit->second;
            } else {
                auto [it, inserted] = folderTitleDiskChecks.emplace(q.cacheKey, std::nullopt);
                if (inserted) {
                    it->second = media_art::tryReadCachedMediaTitle(q.cacheKey);
                    if (it->second.has_value() && !it->second->empty()) {
                        shared->cacheMediaTitle(q.cacheKey, *it->second);
                    }
                }
                officialTitle = it->second;
            }
        }
        if (q.kind == media_art::MediaQueryKind::Movie && !q.year.has_value() && !officialTitle.has_value()) {
            continue;
        }
        media_art::MediaOverlayInfo info;
        info.kind = q.kind;
        info.cacheKey = q.cacheKey;
        info.year = q.year;
        info.season = q.season;
        info.episode = q.episode;
        info.title = officialTitle.has_value() ? *officialTitle : media_art::formatDisplayTitle(q.title);
        if (!info.title.empty()) {
            thumbMediaOverlays[newIdx] = std::move(info);
        }
    }
}

void ExplorerWindow::syncThumbFilesFromFolderIndex(
        const std::optional<std::filesystem::path>& focusPath,
        const size_t fallbackIndex) {
    stopVideoPreview();
    std::string lowerQuery = searchInput.text;
    for (char& ch : lowerQuery) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }

    std::vector<std::filesystem::path> dirs;
    std::vector<std::filesystem::path> files;

    if (similarReviewActive) {
        std::error_code ec;
        for (const auto& p : similarGroupedPaths) {
            if (std::filesystem::exists(p, ec) && !ec && filenameMatchesQuery(p, lowerQuery)) {
                files.push_back(p);
            }
            ec.clear();
        }
    } else {
        dirs = folderIndex.allDirectories();
        files = folderIndex.allNonDirectoryFiles();

        if (thumbFavoritesOnly) {
            reloadFavoritesIfChanged();
            std::vector<std::filesystem::path> filtered;
            filtered.reserve(files.size());
            for (auto& f : files) {
                if (favorites.contains(f)) {
                    filtered.push_back(std::move(f));
                }
            }
            if (filtered.empty()) {
                thumbFavoritesOnly = false;
                showToast("Favorites Cleared", "No favorites remain in this folder.", ModalTone::Warning);
            } else {
                dirs.clear();
                files = std::move(filtered);
            }
        }

        if (thumbFilterType == ExplorerFilterType::Images) {
            dirs.clear();
            std::erase_if(files, [](const std::filesystem::path& f) {
                return !FolderIndex::isSupportedImageExtension(f);
            });
        } else if (thumbFilterType == ExplorerFilterType::Videos) {
            dirs.clear();
            std::erase_if(files, [](const std::filesystem::path& f) {
                return !isSupportedVideoExtension(f);
            });
        } else if (thumbFilterType == ExplorerFilterType::Animated) {
            dirs.clear();
            std::erase_if(files, [](const std::filesystem::path& f) {
                return !FolderIndex::isSupportedImageExtension(f) || !isAnimatedCandidateExtension(f);
            });
        } else if (thumbFilterType == ExplorerFilterType::Folders) {
            files.clear();
        }

        if (thumbFilterOrient != ExplorerOrientationFilter::Any && shared != nullptr) {
            dirs.clear();
            std::vector<std::filesystem::path> shaped;
            for (auto& f : files) {
                if (!FolderIndex::isSupportedImageExtension(f)) continue;
                const auto it = shared->aspectRatioCache.find(utf8FromPath(f));
                if (it == shared->aspectRatioCache.end()) continue;
                const float ar = it->second;
                const bool match =
                        (thumbFilterOrient == ExplorerOrientationFilter::Landscape && ar > 1.08f) ||
                        (thumbFilterOrient == ExplorerOrientationFilter::Portrait && ar < 0.92f) ||
                        (thumbFilterOrient == ExplorerOrientationFilter::Square && ar >= 0.92f && ar <= 1.08f);
                if (match) shaped.push_back(std::move(f));
            }
            files = std::move(shaped);
        }

        if (thumbFilterColor >= 1 && thumbFilterColor <= 9 && shared != nullptr) {
            dirs.clear();
            const uint16_t wantBit = static_cast<uint16_t>(1u << (thumbFilterColor - 1));
            std::vector<std::filesystem::path> colored;
            for (auto& f : files) {
                const auto it = shared->colorMaskCache.find(utf8FromPath(f));
                if (it != shared->colorMaskCache.end() && (it->second & wantBit) != 0) {
                    colored.push_back(std::move(f));
                }
            }
            files = std::move(colored);
        }

        if (!lowerQuery.empty()) {
            auto filterByName = [&](std::vector<std::filesystem::path>& vec) {
                std::vector<std::filesystem::path> out;
                out.reserve(vec.size());
                for (auto& p : vec) {
                    if (filenameMatchesQuery(p, lowerQuery)) out.push_back(std::move(p));
                }
                vec = std::move(out);
            };
            filterByName(dirs);
            filterByName(files);
        }
    }
    const size_t newDirCount = dirs.size();
    const std::filesystem::path prevFocus = focusedThumbPath();

    std::vector<std::filesystem::path> combined;
    combined.reserve(dirs.size() + files.size());
    for (auto& d : dirs) combined.push_back(std::move(d));
    for (auto& f : files) combined.push_back(std::move(f));

    if (combined != thumbFiles || newDirCount != thumbDirCount) {
        // Keep all 1022 GPU thumbnail slots warm across tabs & folder navigation (path-keyed LRU)
        // so switching back and forth between tabs or Back/Forward is 0ms with zero redraw.
        std::unordered_map<std::string, uint32_t> pathToSlot;
        pathToSlot.reserve(256);
        for (uint32_t i = 0; i < THUMB_DYNAMIC_SLOTS; i++) {
            if (thumbGpuSlots[i].occupied && !thumbGpuSlots[i].pathKey.empty()) {
                pathToSlot[thumbGpuSlots[i].pathKey] = i;
            }
        }
        std::unordered_set<std::string> failedPaths;
        failedPaths.reserve(thumbFailedIndices.size());
        for (const size_t oldIdx : thumbFailedIndices) {
            if (oldIdx < thumbFiles.size()) {
                failedPaths.insert(utf8FromPath(thumbFiles[oldIdx]));
            }
        }

        thumbFolderGen++;
        thumbFiles = std::move(combined);
        thumbFilenamesUtf8.clear();
        thumbDirCount = newDirCount;
        thumbFileToSlot.clear();
        thumbFailedIndices.clear();
        populateThumbMediaOverlays();

        for (size_t newIdx = 0; newIdx < thumbFiles.size(); newIdx++) {
            const std::string key = utf8FromPath(thumbFiles[newIdx]);
            if (const auto it = pathToSlot.find(key); it != pathToSlot.end()) {
                const uint32_t slotIdx = it->second;
                ThumbGpuSlot& gs = thumbGpuSlots[slotIdx];
                bool stale = false;
                if (!isThumbDirectory(newIdx) && gs.fileStamp.valid) {
                    const file_utils::FileStamp curStamp = file_utils::readFileStamp(thumbFiles[newIdx]);
                    if (!curStamp.valid || curStamp != gs.fileStamp) {
                        stale = true;
                    }
                }
                if (stale) {
                    if (shared != nullptr && !gs.pathKey.empty()) {
                        shared->aspectRatioCache.erase(gs.pathKey);
                        shared->colorMaskCache.erase(gs.pathKey);
                    }
                    gs.occupied = false;
                    gs.packedQuadrant = false;
                    gs.fromMediaArt = false;
                    gs.isMoviePoster = false;
                    gs.fileStamp = {};
                    gs.pathKey.clear();
                } else {
                    gs.folderGeneration = thumbFolderGen;
                    gs.fileIndex = newIdx;
                    gs.lastUsedTick = ++thumbLruTick;
                    thumbFileToSlot[newIdx] = slotIdx;
                }
            }
            if (failedPaths.find(key) != failedPaths.end()) {
                thumbFailedIndices.insert(newIdx);
            }
        }
        thumbCache.setFolder(thumbFolderGen, thumbFiles);
        scheduleMediaArtForCurrentFolder();
        populateThumbAspectRatios(/*probeUncachedImages=*/thumbGalleryMode);
    }

    size_t nextSel = fallbackIndex;
    bool foundFocus = false;
    if (focusPath.has_value() && !focusPath->empty()) {
        for (size_t i = 0; i < thumbFiles.size(); i++) {
            if (pathsEqual(thumbFiles[i], *focusPath)) {
                nextSel = i;
                foundFocus = true;
                break;
            }
        }
    }
    thumbSelected = thumbFiles.empty() ? 0 : std::min(nextSel, thumbFiles.size() - 1);

    // Keep what is still here selected. Select the focused item instead if the caller moved the focus to it
    // (a new or renamed file, say), or if everything that was selected is gone.
    const std::filesystem::path focus = focusedThumbPath();
    const bool focusMoved = focus != prevFocus;
    const bool hadSelection = !thumbSelection.empty();
    thumbSelection.keepOnly(thumbFiles);
    if (focus.empty()) {
        thumbSelection.clear();
    } else if ((foundFocus && focusMoved) || (thumbSelection.empty() && (hadSelection || focusMoved))) {
        thumbSelection.selectOnly(focus);
    }
    if (const std::optional<size_t> selected = activeThumbIndex(); focusMoved && selected.has_value()) {
        thumbSelected = *selected;  // The old focus is gone, so move to something that is still selected.
    }
    if (thumbSelected < thumbFiles.size()) {
        updateWindowTitle(thumbFiles[thumbSelected]);
    } else {
        updateWindowTitle(activeFolderPath());
    }
}

void ExplorerWindow::applySortOrder(const FolderSortOrder order, const std::optional<bool> ascending) {
    const bool targetAsc = ascending.has_value()
            ? *ascending
            : (order != folderIndex.sortOrder() ? defaultSortAscending(order) : folderIndex.sortAscending());
    if (folderIndex.sortOrder() == order && folderIndex.sortAscending() == targetAsc) return;
    const std::filesystem::path prevItemPath = focusedThumbPath();
    const std::filesystem::path focusImgPath = activeContextFilePath();
    const std::optional<std::filesystem::path> focusImg =
            focusImgPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusImgPath);
    folderIndex.setSortOrder(order, focusImg, targetAsc);
    prefetcher.requestNeighbors();
    if (thumbnailMode) {
        const std::optional<std::filesystem::path> thumbFocus =
                prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
        syncThumbFilesFromFolderIndex(thumbFocus, thumbSelected);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        uiDirty = true;
        needsRender = true;
    }
    const int savedSort = (order == FolderSortOrder::Name) ? 1 : 0;
    updateFolderSettings([savedSort, targetAsc](AppSettings& s) {
        s.sortOrder = savedSort;
        s.sortAscending = targetAsc;
    });
    log(std::string("Sort order: ")
            + (order == FolderSortOrder::LastModified ? "Last Modified" : "Name")
            + (targetAsc ? " (Ascending)" : " (Descending)"));
}

void ExplorerWindow::applySortDirection(const bool ascending) {
    applySortOrder(folderIndex.sortOrder(), ascending);
}

void ExplorerWindow::cycleSortOrder() {
    const FolderSortOrder next = (folderIndex.sortOrder() == FolderSortOrder::LastModified)
            ? FolderSortOrder::Name
            : FolderSortOrder::LastModified;
    applySortOrder(next);
}

void ExplorerWindow::navigateThumbnailDirectory(
        const std::filesystem::path& dirPath,
        const std::optional<std::filesystem::path>& focusChildPath,
        const bool recordHistory,
        const std::optional<double> restoreScrollY,
        const int maxPreloadMs) {
    if (activeWindow() == nullptr) return;
    const std::filesystem::path cleanDir = resolveFullPath(stripTrailingSeparators(dirPath));
    std::error_code ec;
    if (!std::filesystem::is_directory(cleanDir, ec) || ec) return;

    const std::filesystem::path prevDir = activeFolderPath();
    if (recordHistory && !prevDir.empty() && !pathsEqual(prevDir, cleanDir) && !explorerTabs.empty()) {
        ExplorerTab& tab = explorerTabs[activeTabIndex];
        tab.backHistory.push_back(prevDir);
        tab.forwardHistory.clear();
    }

    stopSlideshow(false);
    clearAllFilters(/*refresh=*/false);
    closeDropdown();
    closeContextMenu();
    applyFolderSettings(cleanDir);
    folderIndex.setDirectory(cleanDir);
    folderWatcher.watch(cleanDir);

    ensureThumbResourcesInitialized();
    ensureUiResourcesInitialized();
    const bool wasAlreadyThumb = thumbnailMode;
    const MonitorBounds monitor = (fullscreen || blackBackground)
            ? fullscreenMonitor
            : monitorForWindow(activeWindow());
    showingEmptyMessage = false;
    fullscreen = false;
    if (viewSizeMode == ViewSizeMode::Fullscreen) {
        viewSizeMode = ViewSizeMode::Fit80;
    }
    thumbnailMode = true;
    applyBackgroundClearColors();

    syncThumbFilesFromFolderIndex(focusChildPath, 0);
    syncActiveTabState(cleanDir);

    const WindowRect targetRect = (wasAlreadyThumb && explorerChromeVisible)
            ? currentWindowRect()
            : (hasExplorerSavedRect
                    ? explorerSavedRect
                    : (explorerChromeVisible
                            ? defaultExplorerWindowRect(monitor)
                            : centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout)));
    prepareExplorerStateAndRegions(targetRect.width, targetRect.height);
    if (restoreScrollY.has_value()) {
        const ThumbGridMetrics gm = computeThumbMetrics(targetRect.width, targetRect.height);
        thumbScrollY = std::clamp(*restoreScrollY, 0.0, gm.maxScrollY);
    } else {
        thumbScrollY = 0.0;
        ensureSelectedThumbVisible(targetRect.width, targetRect.height);
    }
    // Decode & upload the visible page of icons/thumbnails behind the scenes while the
    // previous folder stays undisturbed on screen, then present atomically in a single VSync!
    if (maxPreloadMs > 0) {
        preloadVisibleThumbsBeforePresent(targetRect.width, targetRect.height, maxPreloadMs);
    } else {
        scheduleVisibleThumbnails(targetRect.width, targetRect.height);
    }
    setSceneMode(true);
    if (shown && windowHost.matchesWindowRect(activeSlot, targetRect) && !windowHost.hasClipRegion(activeSlot)) {
        // Same window rect: render in-place on the active Vulkan swapchain (zero HWND hide/show DWM flash!).
        updateSlotLayout(active(), targetRect.width, targetRect.height);
        renderSlot(active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
    } else {
        swapToStandby(targetRect, std::nullopt);
    }
    updateWindowTitle(cleanDir);
    log("Opened Explorer directory: " + utf8FromPath(activeFolderPath())
            + " (items=" + std::to_string(thumbFiles.size())
            + ", dirs=" + std::to_string(thumbDirCount) + ")");
}

void ExplorerWindow::navigateBackInTab() {
    if (!thumbnailMode || explorerTabs.empty()) {
        navigateToParentFolder();
        return;
    }
    ExplorerTab& tab = explorerTabs[activeTabIndex];
    if (!tab.backHistory.empty()) {
        const std::filesystem::path curDir = activeFolderPath();
        const std::filesystem::path target = tab.backHistory.back();
        tab.backHistory.pop_back();
        if (!curDir.empty()) tab.forwardHistory.push_back(curDir);
        navigateThumbnailDirectory(target, std::nullopt, /*recordHistory=*/false);
    } else {
        navigateToParentFolder();
    }
}

void ExplorerWindow::navigateForwardInTab() {
    if (!thumbnailMode || explorerTabs.empty()) return;
    ExplorerTab& tab = explorerTabs[activeTabIndex];
    if (tab.forwardHistory.empty()) return;
    const std::filesystem::path curDir = activeFolderPath();
    const std::filesystem::path target = tab.forwardHistory.back();
    tab.forwardHistory.pop_back();
    if (!curDir.empty()) tab.backHistory.push_back(curDir);
    navigateThumbnailDirectory(target, std::nullopt, /*recordHistory=*/false);
}

void ExplorerWindow::openNewExplorerTab(const std::filesystem::path& dirPath) {
    if (!thumbnailMode) return;
    std::filesystem::path target = dirPath.empty() ? platform::userHomeDir() : dirPath;
    std::error_code ec;
    if (!std::filesystem::is_directory(target, ec) || ec) {
        target = activeFolderPath();
    }
    if (target.empty()) return;
    syncActiveTabState(activeFolderPath());
    ExplorerTab tab;
    tab.directory = resolveFullPath(stripTrailingSeparators(target));
    explorerTabs.push_back(std::move(tab));
    activeTabIndex = explorerTabs.size() - 1;
    navigateThumbnailDirectory(explorerTabs[activeTabIndex].directory, std::nullopt, false);
}

void ExplorerWindow::openFolderInNewWindow(const std::filesystem::path& dirPath) {
    if (shared == nullptr) return;
    std::filesystem::path target = dirPath.empty() ? activeFolderPath() : dirPath;
    if (target.empty()) target = platform::userHomeDir();
    target = resolveFullPath(stripTrailingSeparators(target));
    std::error_code ec;
    if (!std::filesystem::is_directory(target, ec) || ec) return;

    PendingNewExplorerWindow req;
    req.sourceId = windowId;
    req.directory = std::move(target);
    req.monitor = (activeWindow() != nullptr) ? monitorForWindow(activeWindow()) : fullscreenMonitor;
    shared->pendingNewExplorer = std::move(req);
}

void ExplorerWindow::switchExplorerTab(const size_t idx) {
    if (!thumbnailMode || idx >= explorerTabs.size() || idx == activeTabIndex) return;
    syncActiveTabState(activeFolderPath());
    activeTabIndex = idx;
    const ExplorerTab& tab = explorerTabs[activeTabIndex];
    const std::optional<std::filesystem::path> focus = tab.selectedPath.empty()
            ? std::nullopt
            : std::optional<std::filesystem::path>(tab.selectedPath);
    navigateThumbnailDirectory(tab.directory, focus, false, tab.scrollY, /*maxPreloadMs=*/450);
}

void ExplorerWindow::closeExplorerTab(const size_t idx, const int maxPreloadMs) {
    if (!thumbnailMode || idx >= explorerTabs.size()) return;
    if (explorerTabs.size() <= 1) {
        closeRequested = true;
        return;
    }
    const bool closingActive = (idx == activeTabIndex);
    explorerTabs.erase(explorerTabs.begin() + static_cast<std::ptrdiff_t>(idx));
    if (activeTabIndex >= explorerTabs.size()) {
        activeTabIndex = explorerTabs.size() - 1;
    } else if (idx < activeTabIndex) {
        activeTabIndex--;
    }
    if (closingActive) {
        const ExplorerTab& tab = explorerTabs[activeTabIndex];
        const std::optional<std::filesystem::path> focus = tab.selectedPath.empty()
                ? std::nullopt
                : std::optional<std::filesystem::path>(tab.selectedPath);
        navigateThumbnailDirectory(tab.directory, focus, false, tab.scrollY, maxPreloadMs);
    } else {
        uiDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::cancelTabDrag() {
    if (!tabDragging) return;
    tabDragging = false;
    tabDragOffsetX = 0.0f;
    windowHost.setMouseCapture(activeSlot, false);
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::detachTabToNewWindow(const size_t idx, const float clientDropX, const float clientDropY) {
    if (!thumbnailMode || shared == nullptr || idx >= explorerTabs.size() || explorerTabs.size() <= 1) return;
    syncActiveTabState(activeFolderPath());
    const ExplorerTab& tab = explorerTabs[idx];
    if (tab.directory.empty()) return;

    int screenX = 0;
    int screenY = 0;
    if (!platform::cursorScreenPos(screenX, screenY)) {
        if (!windowHost.clientToScreen(activeSlot,
                static_cast<int>(std::lround(clientDropX)),
                static_cast<int>(std::lround(clientDropY)),
                screenX, screenY)) {
            const WindowRect cur = currentWindowRect();
            screenX = cur.x + 48;
            screenY = cur.y + 48;
        }
    }

    const WindowRect cur = currentWindowRect();
    const platform::Rect work = platform::monitorWorkAreaAtPoint(screenX, screenY);
    const int w = std::clamp(cur.width, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.width));
    const int h = std::clamp(cur.height, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.height));
    const int grabX = std::clamp(static_cast<int>(std::lround(tabDragGrabOffsetX)), 16, 180);
    const int grabY = 20;

    PendingTearOff req;
    req.sourceId = windowId;
    req.tabIndex = idx;
    req.tab = tab;
    req.rect = {screenX - grabX, screenY - grabY, w, h};
    req.grabX = grabX;
    req.grabY = grabY;
    req.thumbCellSize = thumbLayout.cellSize;
    req.navPaneWidthDip = navPaneWidthDip;
    req.chromeVisible = explorerChromeVisible;
    req.captionsVisible = thumbCaptionsVisible;
    req.galleryMode = thumbGalleryMode;
    req.useMoviePosters = useMoviePosters;
    req.onlineMediaArt = onlineMediaArt;
    req.sortOrder = folderIndex.sortOrder();
    req.sortAscending = folderIndex.sortAscending();
    shared->pendingTearOff = std::move(req);
}

void ExplorerWindow::toggleExplorerChrome() {
    if (!thumbnailMode) return;
    explorerChromeVisible = !explorerChromeVisible;
    const bool savedChrome = explorerChromeVisible;
    updateFolderSettings([savedChrome](AppSettings& s) { s.explorerChromeVisible = savedChrome; });
    const int fbW = active().viewportWidth;
    const int fbH = active().viewportHeight;
    prepareExplorerStateAndRegions(fbW, fbH);
    ensureSelectedThumbVisible(fbW, fbH);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
    if (!explorerChromeVisible) {
        showToast("Minimal Mode", "Press N to restore navigation", ModalTone::Info);
    }
}

void ExplorerWindow::toggleThumbCaptions() {
    if (!thumbnailMode) return;
    thumbCaptionsVisible = !thumbCaptionsVisible;
    const bool savedCaptions = thumbCaptionsVisible;
    updateFolderSettings([savedCaptions](AppSettings& s) { s.thumbCaptionsVisible = savedCaptions; });
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::setThumbGalleryMode(const bool enabled) {
    if (!thumbnailMode || thumbGalleryMode == enabled) return;
    thumbGalleryMode = enabled;
    cachedGalleryValid = false;
    if (thumbGalleryMode) {
        populateThumbAspectRatios(/*probeUncachedImages=*/true);
    }
    updateFolderSettings([enabled](AppSettings& s) { s.thumbGalleryMode = enabled; });
    const int fbW = active().viewportWidth;
    const int fbH = active().viewportHeight;
    prepareExplorerStateAndRegions(fbW, fbH);
    ensureSelectedThumbVisible(fbW, fbH);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::scheduleMediaArtForCurrentFolder() {
    if (shared == nullptr || !thumbnailMode) return;
    if (!onlineMediaArt) {
        shared->mediaArt.cancelWindow(windowId);
        return;
    }
    std::vector<media_art::MediaArtJobItem> items;
    items.reserve(thumbFiles.size());
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (isThumbDirectory(i) || !isSupportedVideoExtension(thumbFiles[i])) continue;
        // Skip items that already have media art loaded for this folder generation.
        if (const auto it = thumbFileToSlot.find(i); it != thumbFileToSlot.end()) {
            const ThumbGpuSlot& gs = thumbGpuSlots[it->second];
            if (gs.occupied && gs.folderGeneration == thumbFolderGen && gs.fromMediaArt) {
                continue;
            }
        }
        items.push_back({i, thumbFiles[i], false});
    }
    const MediaArtMode mode = useMoviePosters
            ? MediaArtMode::MoviePoster
            : MediaArtMode::LandscapeCard;
    shared->mediaArt.enqueueFolderItems(
            windowId,
            thumbFolderGen,
            mode,
            explorerTheme.contentBg.r,
            explorerTheme.contentBg.g,
            explorerTheme.contentBg.b,
            std::move(items));
}

void ExplorerWindow::setOnlineMediaArt(const bool enabled) {
    if (!thumbnailMode || onlineMediaArt == enabled) return;
    stopVideoPreview();
    onlineMediaArt = enabled;
    thumbCache.setOnlineMediaArt(enabled);
    updateFolderSettings([enabled](AppSettings& s) { s.onlineMediaArt = enabled; });
    if (!enabled && shared != nullptr) {
        shared->mediaArt.cancelWindow(windowId);
    }

    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (isThumbDirectory(i) || !isSupportedVideoExtension(thumbFiles[i])) continue;
        if (const auto it = thumbFileToSlot.find(i); it != thumbFileToSlot.end()) {
            const uint32_t slotIdx = it->second;
            thumbGpuSlots[slotIdx].occupied = false;
            thumbGpuSlots[slotIdx].packedQuadrant = false;
            thumbGpuSlots[slotIdx].fromMediaArt = false;
            thumbGpuSlots[slotIdx].isMoviePoster = false;
            thumbGpuSlots[slotIdx].pathKey.clear();
            thumbFileToSlot.erase(it);
        }
        thumbFailedIndices.erase(i);
        if (shared != nullptr) {
            shared->aspectRatioCache.erase(utf8FromPath(thumbFiles[i]));
        }
    }

    thumbFolderGen++;
    for (auto& gs : thumbGpuSlots) {
        if (gs.occupied) gs.folderGeneration = thumbFolderGen;
    }
    thumbAspectGen++;
    cachedGalleryValid = false;
    thumbCache.setFolder(thumbFolderGen, thumbFiles);
    scheduleMediaArtForCurrentFolder();
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::setUseMoviePosters(const bool enabled) {
    if (!thumbnailMode || useMoviePosters == enabled) return;
    stopVideoPreview();
    useMoviePosters = enabled;
    thumbCache.setUseMoviePosters(enabled);
    updateFolderSettings([enabled](AppSettings& s) { s.useMoviePosters = enabled; });

    // Evict video slots so they cleanly switch between widescreen cards and vertical
    // movie posters while keeping folders, images, PDFs, and audio resident in VRAM.
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (isThumbDirectory(i) || !isSupportedVideoExtension(thumbFiles[i])) continue;
        if (const auto it = thumbFileToSlot.find(i); it != thumbFileToSlot.end()) {
            const uint32_t slotIdx = it->second;
            thumbGpuSlots[slotIdx].occupied = false;
            thumbGpuSlots[slotIdx].packedQuadrant = false;
            thumbGpuSlots[slotIdx].fromMediaArt = false;
            thumbGpuSlots[slotIdx].isMoviePoster = false;
            thumbGpuSlots[slotIdx].pathKey.clear();
            thumbFileToSlot.erase(it);
        }
        thumbFailedIndices.erase(i);
        if (shared != nullptr) {
            shared->aspectRatioCache.erase(utf8FromPath(thumbFiles[i]));
        }
        // Keep each video's current aspect ratio until its decoded thumbnail/poster supplies the true dimensions.
    }

    thumbFolderGen++;
    for (auto& gs : thumbGpuSlots) {
        if (gs.occupied) gs.folderGeneration = thumbFolderGen;
    }
    thumbAspectGen++;
    cachedGalleryValid = false;
    thumbCache.setFolder(thumbFolderGen, thumbFiles);
    scheduleMediaArtForCurrentFolder();
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::promptTmdbApiKey() {
    if (shared == nullptr) return;
    ModalDialogConfig cfg;
    cfg.tone = ModalTone::Info;
    cfg.title = "TMDB API Key";
    cfg.message = "Optional: paste a free TMDB Developer API key (v3 key or v4 Read Access Token) from "
                  "themoviedb.org for 16:9 studio backdrops and title logos. Leave blank to use the built-in "
                  "free sources (Apple iTunes, Wikipedia, and TVmaze).";
    cfg.confirmLabel = "Save";
    cfg.cancelLabel = "Cancel";
    cfg.hasInput = true;
    cfg.initialInput = shared->mediaArt.tmdbApiKey();
    cfg.selectStemOnly = false;

    openModalDialog(std::move(cfg), nullptr,
            [this](const bool accepted, std::string key, bool) {
                if (!accepted || shared == nullptr) return;
                while (!key.empty() && std::isspace(static_cast<unsigned char>(key.front()))) key.erase(key.begin());
                while (!key.empty() && std::isspace(static_cast<unsigned char>(key.back()))) key.pop_back();

                if (!SettingsStore::saveTmdbApiKey(key)) {
                    showToast("Save Failed", "Could not save TMDB API key to settings.ini", ModalTone::Danger, 3200);
                    return;
                }
                shared->mediaArt.setTmdbApiKey(key);
                for (auto& w : shared->windows) {
                    if (w && w->thumbnailMode) {
                        w->scheduleMediaArtForCurrentFolder();
                        w->uiDirty = true;
                        w->needsRender = true;
                    }
                }
                showToast(
                        key.empty() ? "TMDB Key Cleared" : "TMDB Key Saved",
                        key.empty() ? "Using built-in free media art sources (iTunes, Wikipedia, TVmaze)"
                                    : "Fetching TMDB backdrops, logos, and posters in the background",
                        ModalTone::Positive, 2800);
            });
}

void ExplorerWindow::setThumbCellSizePreset(const int px) {
    if (!thumbnailMode) return;
    const int clamped = std::clamp(px, 96, 512);
    if (thumbLayout.cellSize == clamped) return;
    thumbLayout.cellSize = clamped;
    cachedGalleryValid = false;
    updateFolderSettings([clamped](AppSettings& s) { s.thumbCellSize = clamped; });
    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::closeDropdown() {
    if (openDropdown == ExplorerDropdownKind::None) return;
    openDropdown = ExplorerDropdownKind::None;
    explorerState.openDropdown = ExplorerDropdownKind::None;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::setOpenDropdown(const ExplorerDropdownKind kind) {
    if (openDropdown == kind) return;
    if (kind != ExplorerDropdownKind::None) {
        closeContextMenu();
        stopVideoPreview();
    }
    openDropdown = kind;
    explorerState.openDropdown = kind;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::closeContextMenu() {
    const bool wasOpen = contextMenu.isOpen() || !contextMenuPaths.empty() || !contextMenuFolderTarget.empty();
    contextMenu.close();
    contextMenuPaths.clear();
    contextMenuFolderTarget.clear();
    contextMenuSingleIsFolder = false;
    contextMenuFromNavOrBreadcrumb = false;
    if (!wasOpen) return;
    windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
    if (!thumbnailMode && !modalActive && !hasActiveToast() && scene != nullptr) {
        uiMesh.hide(scene);
    }
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const {
    int fbW = active().viewportWidth;
    int fbH = active().viewportHeight;
    if (fbW <= 0 || fbH <= 0) {
        windowHost.getClientSize(activeSlot, fbW, fbH);
    }
    outOffX = 0;
    outOffY = 0;
    outW = std::max(1, fbW);
    outH = std::max(1, fbH);
    if (!thumbnailMode && useMonitorBackdropWindow()) {
        activeImageViewportSize(fbW, fbH, outOffX, outOffY, outW, outH);
        outW = std::max(1, outW);
        outH = std::max(1, outH);
    }
}

void ExplorerWindow::toggleExplorerMaximize() {
    if (!thumbnailMode || activeWindow() == nullptr) return;
    if (explorerMaximized) {
        explorerMaximized = false;
        applyExplorerRoundedCorners();
        const WindowRect target = (explorerRestoreRect.width >= 200 && explorerRestoreRect.height >= 200)
                ? explorerRestoreRect
                : defaultExplorerWindowRect(monitorForWindow(activeWindow()));
        swapToStandby(target, std::nullopt);
    } else {
        explorerRestoreRect = currentWindowRect();
        explorerMaximized = true;
        applyExplorerRoundedCorners();
        const platform::Rect work = windowHost.monitorWorkAreaForSlot(activeSlot);
        const WindowRect target{work.x, work.y, work.width, work.height};
        swapToStandby(target, std::nullopt);
    }
}

void ExplorerWindow::refreshSystemTheme() {
    explorerTheme = ExplorerTheme::fromWindowsSystem();
    applyBackgroundClearColors();
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::refreshCurrentFolder() {
    const std::filesystem::path dir = activeFolderPath();
    if (dir.empty()) return;
    const std::filesystem::path prevFocus = focusedThumbPath();
    // Invalidate cached GPU slots for the current folder so manual Refresh reloads changed files.
    for (const auto& [idx, slotIdx] : thumbFileToSlot) {
        thumbGpuSlots[slotIdx].occupied = false;
        thumbGpuSlots[slotIdx].packedQuadrant = false;
        thumbGpuSlots[slotIdx].pathKey.clear();
    }
    thumbFileToSlot.clear();
    thumbFailedIndices.clear();
    if (folderIndex.directory().empty()) {
        folderIndex.setDirectory(dir);
    } else {
        folderIndex.refresh(std::nullopt);
    }
    if (thumbnailMode) {
        ensureThumbResourcesInitialized();
    }
    reloadFavoritesIfChanged();
    folderWatcher.clearPending();
    const std::optional<std::filesystem::path> focusOpt =
            prevFocus.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevFocus);
    syncThumbFilesFromFolderIndex(focusOpt, thumbSelected);
    // Always bump generation and re-register with thumbCache even when the file list is unchanged
    // so cleared GPU slots are re-decoded cleanly and scheduleVisibleThumbnails() never early-returns.
    thumbFolderGen++;
    for (auto& gs : thumbGpuSlots) {
        if (gs.occupied) gs.folderGeneration = thumbFolderGen;
    }
    thumbCache.setFolder(thumbFolderGen, thumbFiles);
    scheduleMediaArtForCurrentFolder();
    populateThumbAspectRatios(/*probeUncachedImages=*/thumbGalleryMode);
    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::navigateToParentFolder() {
    if (transferInProgress) return;
    const std::filesystem::path curDir = activeFolderPath();
    if (curDir.empty()) {
        log("Navigate to parent skipped: active folder is empty");
        return;
    }
    const std::filesystem::path parent = stripTrailingSeparators(curDir.parent_path());
    if (parent.empty() || pathsEqual(parent, curDir)) {
        log("Navigate to parent skipped: already at root (" + utf8FromPath(curDir) + ")");
        return;
    }
    log("Navigate to parent: " + utf8FromPath(curDir) + " -> " + utf8FromPath(parent));
    navigateThumbnailDirectory(parent, curDir, true);
}

void ExplorerWindow::enterThumbnailMode() {
    if (thumbnailMode || showingEmptyMessage || activeWindow() == nullptr) return;
    if (!folderIndex.isReady()) {
        showToast("Indexing Folder", "Please wait while files are scanned.", ModalTone::Warning);
        return;
    }
    stopSlideshow(false);
    ensureThumbResourcesInitialized();
    ensureUiResourcesInitialized();

    const MonitorBounds monitor = (fullscreen || blackBackground)
            ? fullscreenMonitor
            : monitorForWindow(activeWindow());
    fullscreen = false;
    if (viewSizeMode == ViewSizeMode::Fullscreen) {
        viewSizeMode = ViewSizeMode::Fit80;
    }
    thumbnailMode = true;
    panningImage = false;
    applyBackgroundClearColors();

    const std::optional<std::filesystem::path> focus =
            currentFilePath.empty() ? std::nullopt : std::optional<std::filesystem::path>(currentFilePath);
    syncThumbFilesFromFolderIndex(focus, thumbDirCount + folderIndex.currentIndex());

    const WindowRect targetRect = hasExplorerSavedRect
            ? explorerSavedRect
            : (explorerChromeVisible
                    ? defaultExplorerWindowRect(monitor)
                    : centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout));
    prepareExplorerStateAndRegions(targetRect.width, targetRect.height);
    thumbScrollY = 0.0;
    ensureSelectedThumbVisible(targetRect.width, targetRect.height);
    preloadVisibleThumbsBeforePresent(targetRect.width, targetRect.height, 90);
    setSceneMode(true);
    swapToStandby(targetRect, std::nullopt);
    log("Entered Explorer/Thumbnail mode: " + utf8FromPath(activeFolderPath())
            + " (items=" + std::to_string(thumbFiles.size())
            + ", dirs=" + std::to_string(thumbDirCount) + ")");
}

void ExplorerWindow::exitThumbnailModeAndOpenSelected(
        const bool toggledByKey,
        const std::optional<ViewSizeMode> initialViewSizeMode,
        const bool startSlideshow) {
    if (!thumbnailMode) return;
    stopVideoPreview();
    if (thumbSelected < thumbFiles.size() && isThumbDirectory(thumbSelected)) {
        if (!toggledByKey || !hasLoadedImage) {
            navigateThumbnailDirectory(thumbFiles[thumbSelected], std::nullopt, true);
            return;
        }
        // Pressed T while hovering a folder tile -> return to previously open image cleanly.
        if (!explorerMaximized) {
            explorerSavedRect = currentWindowRect();
            hasExplorerSavedRect = (explorerSavedRect.width >= 200 && explorerSavedRect.height >= 200);
        }
        thumbCache.clearPending();
        if (shared != nullptr) shared->mediaArt.cancelWindow(windowId);
        thumbnailMode = false;
        setSceneMode(false);
        applyBackgroundClearColors();
        const MonitorBounds monitor = monitorForWindow(activeWindow());
        if (blackBackground) {
            fullscreenMonitor = monitor;
            const WindowRect monRect{
                    monitor.x, monitor.y,
                    monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
            swapToStandby(monRect, std::nullopt);
            return;
        }
        const int contentW = imageWidth > 0 ? imageWidth : DEFAULT_WINDOW_WIDTH;
        const int contentH = imageHeight > 0 ? imageHeight : DEFAULT_WINDOW_HEIGHT;
        const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect rect = windowRectForImage(contentW, contentH, monitor, nonFsMode);
        swapToStandby(rect, std::nullopt);
        return;
    }
    // Non-directory files: resolve Windows .lnk shortcuts to folders/images directly inside epsydo,
    // and open other files/apps/virtual shortcuts in their default Windows application.
    std::filesystem::path imageToOpen;
    if (!toggledByKey && thumbSelected >= thumbDirCount && thumbSelected < thumbFiles.size()) {
        const std::filesystem::path chosen = thumbFiles[thumbSelected];
        if (FolderIndex::isSupportedImageExtension(chosen)) {
            imageToOpen = chosen;
        } else if (initialViewSizeMode.has_value() || startSlideshow) {
            // Image presentation commands (Fullscreen, Actual Size, Slideshow) must never invoke the OS shell launcher.
            return;
        } else {
            const platform::ShellShortcutInfo lnk = platform::resolveShellShortcut(chosen);
            if (lnk.isShortcut) {
                if (!lnk.hasArguments && lnk.targetExists && lnk.targetIsDirectory) {
                    navigateThumbnailDirectory(lnk.targetPath, std::nullopt, true);
                    return;
                }
                if (!lnk.hasArguments && lnk.targetExists && !lnk.targetIsDirectory &&
                    FolderIndex::isSupportedImageExtension(lnk.targetPath)) {
                    imageToOpen = lnk.targetPath;
                } else if (lnk.hasTargetPath && !lnk.targetExists) {
                    showToast("Broken Shortcut", "Target not found: " + utf8FromPath(lnk.targetPath),
                            ModalTone::Warning, 3000);
                    return;
                } else {
                    stopVideoPreview();
                    if (!platform::openFileWithDefaultApp(chosen)) {
                        showToast("Open Failed", "Could not open " + utf8FromPath(chosen.filename()),
                                ModalTone::Danger, 2800);
                    }
                    return;
                }
            } else {
                stopVideoPreview();
                if (!platform::openFileWithDefaultApp(chosen)) {
                    showToast("Open Failed", "Could not open " + utf8FromPath(chosen.filename()),
                            ModalTone::Danger, 2800);
                }
                return;
            }
        }
    }
    // Double-clicking (or pressing Enter on) an image opens it in its own borderless Image View
    // window while keeping the Explorer folder view open underneath!
    if (!toggledByKey && shared != nullptr && !imageToOpen.empty()) {
        PendingOpenImage req;
        req.sourceId = windowId;
        req.imagePath = imageToOpen;
        req.monitor = (activeWindow() != nullptr) ? monitorForWindow(activeWindow()) : fullscreenMonitor;
        req.sortOrder = folderIndex.sortOrder();
        req.sortAscending = folderIndex.sortAscending();
        req.thumbCellSize = thumbLayout.cellSize;
        req.navPaneWidthDip = navPaneWidthDip;
        req.chromeVisible = explorerChromeVisible;
        req.captionsVisible = thumbCaptionsVisible;
        req.galleryMode = thumbGalleryMode;
        req.useMoviePosters = useMoviePosters;
        req.onlineMediaArt = onlineMediaArt;
        req.initialViewSizeMode = initialViewSizeMode;
        req.startSlideshow = startSlideshow;
        shared->pendingOpenImage = std::move(req);
        return;
    }
    if (!explorerMaximized) {
        explorerSavedRect = currentWindowRect();
        hasExplorerSavedRect = (explorerSavedRect.width >= 200 && explorerSavedRect.height >= 200);
    }
    if (blackBackground) {
        fullscreenMonitor = monitorForWindow(activeWindow());
    }
    if (thumbSelected >= thumbDirCount && thumbSelected < thumbFiles.size() &&
        FolderIndex::isSupportedImageExtension(thumbFiles[thumbSelected])) {
        const std::filesystem::path chosen = thumbFiles[thumbSelected];
        selectFolderIndexByPath(chosen);
        if (loadImage(chosen, true, false)) return;
    }
    // Fallback if no images exist in folder or selected failed to decode.
    if (!hasLoadedImage) return;
    thumbCache.clearPending();
    if (shared != nullptr) shared->mediaArt.cancelWindow(windowId);
    thumbnailMode = false;
    setSceneMode(false);
    applyBackgroundClearColors();
    const MonitorBounds monitor = blackBackground ? fullscreenMonitor : monitorForWindow(activeWindow());
    if (blackBackground) {
        const WindowRect monRect{
                monitor.x, monitor.y,
                monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
        swapToStandby(monRect, std::nullopt);
        return;
    }
    const int contentW = (hasLoadedImage && imageWidth > 0) ? imageWidth : DEFAULT_WINDOW_WIDTH;
    const int contentH = (hasLoadedImage && imageHeight > 0) ? imageHeight : DEFAULT_WINDOW_HEIGHT;
    const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
            ? ViewSizeMode::Actual
            : ViewSizeMode::Fit80;
    const WindowRect rect = windowRectForImage(contentW, contentH, monitor, nonFsMode);
    swapToStandby(rect, std::nullopt);
}

std::filesystem::path ExplorerWindow::focusedThumbPath() const {
    return thumbSelected < thumbFiles.size() ? thumbFiles[thumbSelected] : std::filesystem::path{};
}

std::optional<size_t> ExplorerWindow::activeThumbIndex() const {
    if (thumbSelection.empty()) return std::nullopt;
    if (thumbSelected < thumbFiles.size() && thumbSelection.contains(thumbFiles[thumbSelected])) return thumbSelected;
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (thumbSelection.contains(thumbFiles[i])) return i;
    }
    return std::nullopt;
}

void ExplorerWindow::selectAllThumbnails() {
    thumbSelection.selectAll(thumbFiles);
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::clearThumbSelection() {
    if (thumbSelection.empty()) return;
    thumbSelection.clear();
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::selectThumbnailIndex(const size_t newIndex, const bool scrollToShow, const SelectMode mode) {
    if (thumbFiles.empty()) return;
    thumbSelected = std::min(newIndex, thumbFiles.size() - 1);
    switch (mode) {
        case SelectMode::Only: thumbSelection.selectOnly(thumbFiles[thumbSelected]); break;
        case SelectMode::Toggle: thumbSelection.toggle(thumbFiles[thumbSelected]); break;
        case SelectMode::Range: thumbSelection.selectRange(thumbFiles, thumbSelected, false); break;
        case SelectMode::AddRange: thumbSelection.selectRange(thumbFiles, thumbSelected, true); break;
        case SelectMode::FocusOnly: break;
    }
    updateWindowTitle(thumbFiles[thumbSelected]);
    if (scrollToShow) {
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
    } else if (isSelectedThumbRendering()) {
        // Bump newly selected unrendered tile to the front of the worker queue immediately.
        thumbQueueDirty = true;
    }
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::handleThumbNavigation() {
    const SelectMode selectMode = std::exchange(pendingThumbExtend, false) ? SelectMode::Range : SelectMode::Only;
    if (!thumbnailMode) {
        pendingThumbMoveX = 0;
        pendingThumbMoveY = 0;
        pendingThumbPage = 0;
        pendingThumbHome = false;
        pendingThumbEnd = false;
        pendingThumbScrollDelta = 0.0;
        return;
    }
    const int fbW = active().viewportWidth;
    const int fbH = active().viewportHeight;
    const ThumbGridMetrics m = computeThumbMetrics(fbW, fbH);

    if (const double scrollDelta = std::exchange(pendingThumbScrollDelta, 0.0); scrollDelta != 0.0) {
        const double nextScroll = std::clamp(thumbScrollY + scrollDelta, 0.0, m.maxScrollY);
        if (nextScroll != thumbScrollY) {
            thumbScrollY = nextScroll;
            thumbQueueDirty = true;
            thumbGridDirty = true;
            needsRender = true;
        }
    }

    if (thumbFiles.empty()) {
        pendingThumbMoveX = 0;
        pendingThumbMoveY = 0;
        pendingThumbPage = 0;
        pendingThumbHome = false;
        pendingThumbEnd = false;
        return;
    }

    ptrdiff_t idx = static_cast<ptrdiff_t>(thumbSelected);
    const ptrdiff_t maxIdx = static_cast<ptrdiff_t>(thumbFiles.size()) - 1;
    bool moved = false;

    if (std::exchange(pendingThumbHome, false)) {
        idx = 0;
        moved = true;
    }
    if (std::exchange(pendingThumbEnd, false)) {
        idx = maxIdx;
        moved = true;
    }
    if (const int dx = std::exchange(pendingThumbMoveX, 0); dx != 0) {
        idx = std::clamp<ptrdiff_t>(idx + dx, 0, maxIdx);
        moved = true;
    }
    if (const int dy = std::exchange(pendingThumbMoveY, 0); dy != 0) {
        if (m.galleryMode && m.rows > 0) {
            const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
            const ThumbTileBox curBox = m.tileAt(static_cast<size_t>(idx), thumbLayout.cellSize, pad);
            const float targetCx = curBox.x + curBox.w * 0.5f;
            const int targetRow = std::clamp(curBox.row + dy, 0, m.rows - 1);
            size_t rStart = 0, rEnd = 0;
            m.rowRange(targetRow, thumbFiles.size(), rStart, rEnd);
            if (rEnd > rStart) {
                size_t bestIdx = rStart;
                float bestDist = 1e9f;
                for (size_t cand = rStart; cand < rEnd; cand++) {
                    const ThumbTileBox cb = m.tileAt(cand, thumbLayout.cellSize, pad);
                    const float dist = std::abs((cb.x + cb.w * 0.5f) - targetCx);
                    if (dist < bestDist) {
                        bestDist = dist;
                        bestIdx = cand;
                    }
                }
                idx = static_cast<ptrdiff_t>(bestIdx);
            }
        } else {
            idx = std::clamp<ptrdiff_t>(idx + static_cast<ptrdiff_t>(dy) * m.cols, 0, maxIdx);
        }
        moved = true;
    }
    if (const int page = std::exchange(pendingThumbPage, 0); page != 0) {
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
        if (m.galleryMode && m.rows > 0) {
            const double targetScrollY = std::clamp(
                    thumbScrollY + static_cast<double>(page) * std::max(100.0, static_cast<double>(m.gridH) * 0.85),
                    0.0, m.maxScrollY);
            thumbScrollY = targetScrollY;
            int firstR = 0, lastR = -1;
            m.visibleRowRange(thumbScrollY, pad, firstR, lastR);
            size_t rStart = 0, rEnd = 0;
            m.rowRange(page > 0 ? lastR : firstR, thumbFiles.size(), rStart, rEnd);
            if (rEnd > rStart) {
                idx = static_cast<ptrdiff_t>(rStart);
            }
            selectThumbnailIndex(static_cast<size_t>(idx), false, selectMode);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            uiDirty = true;
            needsRender = true;
            moved = false;
        } else {
            const int pageRows = std::max(1, m.visibleRows);
            const int curRow = static_cast<int>(idx / static_cast<ptrdiff_t>(m.cols));
            const int curCol = static_cast<int>(idx % static_cast<ptrdiff_t>(m.cols));
            const int curTopRow = std::clamp(
                    static_cast<int>(std::floor((thumbScrollY + 0.5) / static_cast<double>(m.stepY))),
                    0, std::max(0, m.rows - 1));
            const int maxTopRow = std::max(0, m.rows - pageRows);
            const int nextTopRow = std::clamp(curTopRow + page * pageRows, 0, maxTopRow);
            const int nextRow = std::clamp(curRow + page * pageRows, 0, std::max(0, m.rows - 1));
            idx = std::clamp<ptrdiff_t>(
                    static_cast<ptrdiff_t>(nextRow) * m.cols + curCol, 0, maxIdx);

            // Advance the page viewport directly in whole-row steps so grid lines never shift.
            const double targetScrollY = std::clamp(
                    static_cast<double>(nextTopRow) * static_cast<double>(m.stepY), 0.0, m.maxScrollY);
            if (targetScrollY != thumbScrollY) {
                thumbScrollY = targetScrollY;
                thumbQueueDirty = true;
                thumbGridDirty = true;
                needsRender = true;
            }
            selectThumbnailIndex(static_cast<size_t>(idx), false, selectMode);
            ensureSelectedThumbVisible(fbW, fbH);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            needsRender = true;
            moved = false;
        }
    }
    if (moved) {
        selectThumbnailIndex(static_cast<size_t>(idx), true, selectMode);
    }
}

void ExplorerWindow::openDirectoryInThumbnails(const std::filesystem::path& dirPath) {
    const std::filesystem::path cleanDir = stripTrailingSeparators(dirPath);
    FolderIndex probe;
    probe.setSortOrder(folderIndex.sortOrder(), std::nullopt, folderIndex.sortAscending());
    probe.setDirectory(cleanDir);
    if (probe.allDirectories().empty() && probe.allFiles().empty() && probe.allOtherFiles().empty()) {
        showUserMessage("No supported files or folders found in: " + utf8FromPath(cleanDir), true);
        return;
    }
    navigateThumbnailDirectory(cleanDir);
}
