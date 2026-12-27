#include "viewer_app.h"
#include "settings.h"
#include "thumb_disk_cache.h"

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

namespace {

// The folder itself, or the closest folder above it that still exists, or else the home folder.
std::filesystem::path nearestExistingFolder(std::filesystem::path folder) {
    while (!folder.empty()) {
        std::error_code ec;
        if (std::filesystem::is_directory(folder, ec) && !ec) return folder;
        const std::filesystem::path parent = folder.parent_path();
        if (parent == folder) break;
        folder = parent;
    }
    return platform::userHomeDir();
}

// Takes the most recent folder from a Back or Forward list, dropping ones that are gone or already open.
std::filesystem::path takeExistingFolder(std::vector<std::filesystem::path>& history, const std::filesystem::path& current) {
    while (!history.empty()) {
        const std::filesystem::path folder = history.back();
        history.pop_back();
        std::error_code ec;
        if (std::filesystem::is_directory(folder, ec) && !ec && !pathsEqual(folder, current)) return folder;
    }
    return {};
}

// Opening a folder waits this long for its file list, so normal folders appear in one go. Slower ones open
// empty and fill in when the list is there.
constexpr std::chrono::milliseconds FOLDER_LOAD_WAIT{300};

// Quick filter scans finish before this, so they don't flash a progress window.
constexpr int FILTER_PROGRESS_DELAY_MS = 400;

}  // namespace

void ExplorerViewMode::onTick(ViewerApp& app) {
    app.handleThumbNavigation();
    if (app.pollAndUploadCompletedThumbs()) {
        app.thumbGridDirty = true;
        app.needsRender = true;
    }
    app.tickVideoPreview();
}

void ExplorerViewMode::onExternalFolderChange(ViewerApp& app) {
    if (app.transferInProgress) return;
    const std::filesystem::path watchedDir = app.activeFolderPath();
    if (watchedDir.empty()) return;

    // If the currently viewed folder itself was deleted/moved externally while in Explorer View,
    // step cleanly up to the nearest existing parent directory instead of stranding the window.
    std::error_code dirEc;
    if (!std::filesystem::is_directory(watchedDir, dirEc) || dirEc) {
        const std::filesystem::path fallback = nearestExistingFolder(watchedDir);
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
    if (!app.folderIndex.waitUntilReady(FOLDER_LOAD_WAIT)) {
        // Keep showing the old list until the new one is there. tickWindowApp() picks it up.
        app.pendingAsyncTabReload = true;
        app.pendingAsyncTabFocus = prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
        app.pendingAsyncTabScrollY = app.thumbScrollY;
        return;
    }
    const std::vector<std::filesystem::path> latestDirs = app.folderIndex.allDirectories();
    const std::vector<std::filesystem::path> latest = app.folderIndex.allFiles();
    const std::vector<std::filesystem::path> latestOther = app.folderIndex.allOtherFiles();
    app.reloadFavoritesIfChanged();
    log("External folder change in " + utf8FromPath(watchedDir)
            + " (images=" + std::to_string(latest.size())
            + ", dirs=" + std::to_string(latestDirs.size())
            + ", other=" + std::to_string(latestOther.size()) + ")");

    // In Explorer / Thumbnail View, always stay inside Explorer View even when a folder becomes empty.
    const std::optional<std::filesystem::path> thumbFocus =
            prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
    app.syncThumbFilesFromFolderIndex(thumbFocus, app.thumbSelected);
    app.ensureSelectedThumbVisible(app.active().viewportWidth, app.active().viewportHeight);
    app.thumbQueueDirty = true;
    app.thumbGridDirty = true;
    app.starDirty = true;
    app.uiDirty = true;
    app.needsRender = true;
}

void ExplorerViewMode::onDisplayChanged(ViewerApp& app) {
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
        const WindowRect fallback = ViewerApp::defaultExplorerWindowRect(monitor);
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

void ExplorerViewMode::onDeleteAction(ViewerApp& app) {
    app.confirmAndDelete(app.thumbSelection.inOrder(app.thumbFiles));
}

void ExplorerViewMode::onScroll(ViewerApp& app, double, const double yoffset) {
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

void ExplorerViewMode::onKey(ViewerApp& app, const int key, int, const int action, const int mods) {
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
            } else if (!app.launchedIntoExplorer && app.hasLoadedImage) {
                app.enqueueCommand(WindowCommandKind::ToggleThumbnailMode);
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

std::filesystem::path ExplorerViewMode::activeContextPath(const ViewerApp& app) const {
    const std::optional<size_t> idx = app.activeThumbIndex();
    return idx.has_value() ? app.thumbFiles[*idx] : std::filesystem::path{};
}

std::string ExplorerViewMode::buildPinnedHudText(ViewerApp& app) const {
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
// ViewerApp explorer, thumbnail grid, tabs, filters, hover preview & modals
// =============================================================================

void ViewerApp::applyFolderSettings(const std::filesystem::path& dirPath) {
    const AppSettings s = SettingsStore::loadForFolder(dirPath);
    folderIndex.setSortOrder(s.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified);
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
    navPaneWidthDip = std::clamp(s.navPaneWidthDip, 140, 520);
    cachedGalleryValid = false;
    thumbGridDirty = true;
    starDirty = true;
    navRowsCacheDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::saveSettings() const {
    AppSettings s;
    s.sortOrder = (folderIndex.sortOrder() == FolderSortOrder::Name) ? 1 : 0;
    s.thumbCellSize = thumbLayout.cellSize;
    s.viewSizeMode = (viewSizeMode == ViewSizeMode::Fullscreen) ? 1
            : (viewSizeMode == ViewSizeMode::Actual ? 2 : 0);
    if (thumbnailMode) {
        // The grid is never fullscreen, but that must not undo the folder's Fullscreen setting for images.
        s.viewSizeMode = SettingsStore::loadForFolder(activeFolderPath()).viewSizeMode;
    }
    s.blackBackground = blackBackground;
    s.slideshowIntervalMs = slideshowIntervalMs;
    s.slideshowShuffle = slideshowShuffle;
    s.hudPinned = hudPinned;
    s.explorerChromeVisible = explorerChromeVisible;
    s.thumbCaptionsVisible = thumbCaptionsVisible;
    s.thumbGalleryMode = thumbGalleryMode;
    s.navPaneWidthDip = navPaneWidthDip;
    SettingsStore::saveForFolder(activeFolderPath(), s);
}

platform::ToastSoundKind ViewerApp::soundKindForTone(const ModalTone tone) {
    switch (tone) {
        case ModalTone::Positive: return platform::ToastSoundKind::Positive;
        case ModalTone::Warning: return platform::ToastSoundKind::Warning;
        case ModalTone::Danger: return platform::ToastSoundKind::Danger;
        case ModalTone::Custom: return platform::ToastSoundKind::Custom;
        case ModalTone::Info:
        default: return platform::ToastSoundKind::Info;
    }
}

void ViewerApp::showToast(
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

void ViewerApp::dismissToast() {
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

bool ViewerApp::isToastAnimating() const {
    if (!hasActiveToast() || modalActive) return false;
    if (toastElapsedMs < TOAST_FADE_IN_MS) return true;
    if (!toastHovered && toastElapsedMs >= TOAST_FADE_IN_MS + toastHoldMs) return true;
    return false;
}

void ViewerApp::currentToastAnim(const float dpi, float& outOpacity, float& outYOffsetPx) const {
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

void ViewerApp::tickToastTimer() {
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

void ViewerApp::adjustThumbCellSize(const int deltaPx) {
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
    saveSettings();
    const bool newAtlas = ensureThumbResourcesInitialized();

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
        if (newAtlas) preloadVisibleThumbsBeforePresent(fbW, fbH, 250);
    }

    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    needsRender = true;
}

void ViewerApp::toggleFavoritesFilter() {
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
            showToast("Favorites Only",
                    "Showing " + std::to_string(thumbFiles.size()) +
                    (thumbFiles.size() == 1 ? " favorited image" : " favorited images"),
                    ModalTone::Custom);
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

void ViewerApp::populateThumbAspectRatios(const bool probeUncachedImages) {
    thumbAspectRatios.assign(thumbFiles.size(), 1.0f);
    int probedCount = 0;
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (isThumbDirectory(i)) {
            thumbAspectRatios[i] = 1.0f;
            continue;
        }
        if (const auto loaded = thumbAtlas.slots.find(i)) {
            const ThumbGpuSlot& slot = thumbAtlas.slots.at(*loaded);
            if (slot.isFullFrameThumb && slot.width > 0 && slot.height > 0) {
                const float ar = std::clamp(
                        static_cast<float>(slot.width) / static_cast<float>(slot.height), 0.45f, 2.8f);
                thumbAspectRatios[i] = ar;
                if (shared != nullptr && !slot.key.empty()) {
                    shared->cacheAspectRatio(slot.key, ar);
                }
                continue;
            }
        }
        const std::string key = contentKey(thumbFiles[i]);
        if (shared != nullptr) {
            if (const auto it = shared->aspectRatioCache.find(key); it != shared->aspectRatioCache.end()) {
                thumbAspectRatios[i] = it->second;
                continue;
            }
        }
        if (probeUncachedImages && probedCount < 180 && FolderIndex::isSupportedImageExtension(thumbFiles[i])) {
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

ThumbGridMetrics ViewerApp::computeThumbMetrics(const int fbWidth, const int fbHeight) const {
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

int ViewerApp::hitTestThumbnail(const int clientX, const int clientY) const {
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

std::vector<uint8_t> ViewerApp::renderThumbPlaceholderRgba(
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

void ViewerApp::uploadThumbPicture(const uint32_t slot, std::vector<ThumbMipLevel> mips) {
    const ThumbAtlas::Spot spot = thumbAtlas.spotOf(slot);
    for (size_t mip = static_cast<size_t>(thumbAtlas.firstMip); mip < mips.size(); mip++) {
        ThumbMipLevel& m = mips[mip];
        if (m.width <= 0 || m.height <= 0 || m.rgba.empty()) continue;
        const uint32_t dim = static_cast<uint32_t>(ThumbCache::MAX_THUMB_DIM) >> mip;
        thumbAtlas.texture->setImage(*engine, mip - static_cast<size_t>(thumbAtlas.firstMip),
                spot.column * dim, spot.row * dim, spot.layer,
                static_cast<uint32_t>(m.width),
                static_cast<uint32_t>(m.height),
                1,
                pixelBufferFromVector(std::move(m.rgba),
                        filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    }
}

bool ViewerApp::ensureThumbResourcesInitialized(size_t tilesOnScreen) {
    const bool smallTiles = ThumbAtlasSize::isSmallTile(thumbLayout.cellSize);
    if (tilesOnScreen == 0) {
        const WindowRect window = thumbnailMode
                ? currentWindowRect()
                : (hasExplorerSavedRect ? explorerSavedRect : defaultExplorerWindowRect(monitorForWindow(activeWindow())));
        const int cell = std::max(thumbLayout.cellSize, 1);
        tilesOnScreen = static_cast<size_t>(std::max(window.width / cell, 1)) *
                static_cast<size_t>(std::max(window.height, 0) / cell + 2);  // Two rows can be partly visible.
    }
    if (thumbAtlas.texture != nullptr) {
        const bool roomy = tilesOnScreen <= thumbAtlas.slots.capacity() || tilesOnScreen <= thumbAtlas.forTilesOnScreen;
        if (roomy && thumbAtlas.forSmallTiles == smallTiles) return false;
        // Give the memory back first: there may not be room for two.
        thumbGridMesh.hide(scene);
        engine->destroy(thumbAtlas.texture);
        thumbAtlas.texture = nullptr;
        engine->flushAndWait();
    }

    const ThumbAtlasSize size = ThumbAtlasSize::choose(thumbLayout.cellSize, tilesOnScreen);
    thumbAtlas.firstMip = size.firstMip;
    thumbAtlas.forSmallTiles = smallTiles;
    thumbAtlas.forTilesOnScreen = tilesOnScreen;
    thumbAtlas.slots.reset(size.slots() - ThumbAtlasSize::FIXED_SLOTS);
    thumbAtlas.texture = filament::Texture::Builder()
            .width(ThumbAtlasSize::LAYER_DIM)
            .height(ThumbAtlasSize::LAYER_DIM)
            .depth(size.layers)
            .levels(static_cast<uint8_t>(ThumbCache::THUMB_MIP_LEVELS - size.firstMip))
            .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
            .format(filament::Texture::InternalFormat::SRGB8_A8)
            .build(*engine);
    log("Thumbnail texture: " + std::to_string(size.slots()) + " pictures of "
            + std::to_string(ThumbCache::MAX_THUMB_DIM >> size.firstMip) + " px, "
            + formatBytes(size.bytes()));

    static const std::vector<uint8_t> kLoadingPlaceholder = renderThumbPlaceholderRgba(
            ThumbCache::MAX_THUMB_DIM, "Rendering...",
            28, 31, 37, 46, 51, 61, 168, 178, 194);
    static const std::vector<uint8_t> kFailedPlaceholder = renderThumbPlaceholderRgba(
            ThumbCache::MAX_THUMB_DIM, "Unavailable",
            44, 24, 26, 72, 38, 42, 204, 150, 154);
    const auto uploadPlaceholder = [this](const uint32_t slot, const std::vector<uint8_t>& rgba) {
        uploadThumbPicture(slot, ThumbCache::buildMipChain(
                rgba.data(), ThumbCache::MAX_THUMB_DIM, ThumbCache::MAX_THUMB_DIM, /*opaqueEdgeClamp=*/true));
    };
    uploadPlaceholder(thumbAtlas.loadingSlot(), kLoadingPlaceholder);
    uploadPlaceholder(thumbAtlas.failedSlot(), kFailedPlaceholder);

    if (thumbMaterialInstance == nullptr) {
        thumbMaterialInstance = shared->thumbMaterial->createInstance();
        thumbMaterialInstance->setParameter("background", float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
    }
    thumbMaterialInstance->setParameter("thumbs", thumbAtlas.texture, thumbArraySampler());

    thumbCache.start();
    thumbQueueDirty = true;
    thumbGridDirty = true;
    return true;
}

WindowRect ViewerApp::defaultExplorerWindowRect(const MonitorBounds& monitor) {
    const int targetW = std::clamp(static_cast<int>(std::lround(monitor.width * 0.78)), 640, monitor.width);
    const int targetH = std::clamp(static_cast<int>(std::lround(monitor.height * 0.78)), 440, monitor.height);
    return {
        monitor.x + (monitor.width - targetW) / 2,
        monitor.y + (monitor.height - targetH) / 2,
        targetW,
        targetH
    };
}

void ViewerApp::syncUiFontTextureIfNeeded() {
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

void ViewerApp::ensureNavTreeLoaded() {
    if (navInitialized || shared == nullptr) return;
    shared->ensureTemplateNavTreeLoaded();
    navRoots = shared->templateNavRoots;
    navInitialized = true;
    navRowsCacheDirty = true;
}

NavTreeItem* ViewerApp::findNavTreeItem(std::vector<NavTreeItem>& items, const uint64_t nodeId) {
    for (NavTreeItem& item : items) {
        if (item.node.id == nodeId) return &item;
        if (NavTreeItem* found = findNavTreeItem(item.children, nodeId)) return found;
    }
    return nullptr;
}

void ViewerApp::flattenNavTree(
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

std::vector<ExplorerBreadcrumb> ViewerApp::buildBreadcrumbsForPath(const std::filesystem::path& dirPath) {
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

std::string ViewerApp::folderDisplayName(const std::filesystem::path& dirPath) {
    if (dirPath.empty()) return "Explorer";
    const std::filesystem::path clean = stripTrailingSeparators(dirPath);
    const std::string name = utf8FromPath(clean.filename());
    if (!name.empty()) return name;
    return utf8FromPath(clean);
}

void ViewerApp::ensureUiResourcesInitialized() {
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

void ViewerApp::syncActiveTabState(const std::filesystem::path& dir) {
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
    if (pendingAsyncTabReload) {  // The grid isn't filled yet, so keep the place it will open at.
        tab.scrollY = pendingAsyncTabScrollY.value_or(0.0);
        tab.selectedPath = pendingAsyncTabFocus.value_or(std::filesystem::path{});
    } else if (thumbSelected < thumbFiles.size()) {
        tab.selectedPath = thumbFiles[thumbSelected];
    } else {
        tab.selectedPath.clear();
    }
}

const std::string& ViewerApp::cachedThumbFilenameUtf8(const size_t idx) {
    if (thumbFilenamesUtf8.size() != thumbFiles.size()) {
        thumbFilenamesUtf8.assign(thumbFiles.size(), {});
    }
    std::string& cached = thumbFilenamesUtf8[idx];
    if (cached.empty() && idx < thumbFiles.size()) {
        cached = utf8FromPath(thumbFiles[idx].filename());
    }
    return cached;
}

void ViewerApp::prepareExplorerStateAndRegions(const int fbWidth, const int fbHeight) {
    ensureUiResourcesInitialized();
    const float dpi = currentDpiScale();
    const std::filesystem::path curDir = activeFolderPath();
    syncActiveTabState(curDir);

    explorerState.chromeVisible = explorerChromeVisible;
    explorerState.maximized = explorerMaximized;
    explorerState.focused = explorerFocused;
    explorerState.captionsVisible = thumbCaptionsVisible;
    explorerState.galleryMode = thumbGalleryMode;
    explorerState.favoritesOnly = thumbFavoritesOnly;
    explorerState.selectedCount = thumbSelection.size();
    explorerState.canDedupe = folderIndex.isReady() && folderIndex.imageCount() >= 2;
    explorerState.hasFolderFavorites = hasFavoritesInFolder(curDir);
    explorerState.sortOrder = (folderIndex.sortOrder() == FolderSortOrder::Name) ? 1 : 0;
    explorerState.thumbCellSize = thumbLayout.cellSize;
    explorerState.openDropdown = openDropdown;
    explorerState.filterType = thumbFilterType;
    explorerState.filterOrient = thumbFilterOrient;
    explorerState.filterColor = thumbFilterColor;
    explorerState.similarReviewActive = similarReviewActive;
    explorerState.similarLowerResCount = similarLowerRes.size();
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
    const int folderIconLayer = shared != nullptr ? shared->defaultFolderIconLayer : -1;
    bool tabsNeedRebuild = explorerState.tabs.size() != explorerTabs.size();
    if (!tabsNeedRebuild) {
        for (size_t i = 0; i < explorerTabs.size(); i++) {
            if (explorerState.tabs[i].active != (i == activeTabIndex) ||
                explorerState.tabs[i].iconLayer != folderIconLayer ||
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
            tv.iconLayer = folderIconLayer;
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
    std::string leftStatus = (pendingAsyncTabReload && thumbFiles.empty())
            ? std::string("Loading folder...")
            : std::to_string(thumbFiles.size()) + (thumbFiles.size() == 1 ? " item" : " items");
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

void ViewerApp::tryConfirmActiveModal() {
    if (!modalActive) return;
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

bool ViewerApp::runModalDialog(
        ModalDialogConfig cfg,
        std::function<std::string(const std::string&)> validator) {
    if (activeWindow() == nullptr) return false;
    stopVideoPreview();
    ensureUiResourcesInitialized();

    modalState.init(std::move(cfg));
    modalValidator = std::move(validator);
    modalActive = true;
    resetCursorIdle(true);
    windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
    uiDirty = true;
    needsRender = true;
    renderSlot(active());

    while (modalActive && !modalState.finished && !closeRequested &&
           !glfwWindowShouldClose(slots[0].window) &&
           !glfwWindowShouldClose(slots[1].window)) {
        if (modalState.config.hasInput) {
            uiDirty = true;
            needsRender = true;
        }
        if (needsRender) {
            renderSlot(active());
        }
        if (shared != nullptr) {
            for (auto& other : shared->windows) {
                if (other.get() != this && other->needsRender) {
                    other->renderSlot(other->active());
                }
            }
        }
        glfwWaitEventsTimeout(modalState.config.hasInput ? 0.08 : 0.05);
    }

    const bool accepted = modalState.accepted;
    modalActive = false;
    modalValidator = nullptr;
    windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
    resetCursorIdle(true);
    if (!thumbnailMode) {
        uiMesh.hide(scene);
    }
    uiDirty = true;
    needsRender = true;
    renderSlot(active());
    return accepted;
}

bool ViewerApp::showConfirmModal(
        const ModalTone tone,
        const std::string& title,
        const std::string& message,
        const std::string& confirmLabel,
        const std::string& cancelLabel) {
    ModalDialogConfig cfg;
    cfg.tone = tone;
    cfg.title = title;
    cfg.message = message;
    cfg.confirmLabel = confirmLabel;
    cfg.cancelLabel = cancelLabel;
    cfg.hasInput = false;
    return runModalDialog(std::move(cfg));
}

std::optional<std::string> ViewerApp::showInputModal(
        const ModalTone tone,
        const std::string& title,
        const std::string& message,
        const std::string& initialValue,
        const bool selectStemOnly,
        const std::string& confirmLabel,
        std::function<std::string(const std::string&)> validator) {
    ModalDialogConfig cfg;
    cfg.tone = tone;
    cfg.title = title;
    cfg.message = message;
    cfg.confirmLabel = confirmLabel;
    cfg.cancelLabel = "Cancel";
    cfg.hasInput = true;
    cfg.initialInput = initialValue;
    cfg.selectStemOnly = selectStemOnly;
    if (!runModalDialog(std::move(cfg), std::move(validator))) {
        return std::nullopt;
    }
    return modalState.inputText;
}

void ViewerApp::rebuildExplorerUiMesh(const int fbWidth, const int fbHeight, const bool alreadyPrepared) {
    if (engine == nullptr || scene == nullptr) return;
    if (!thumbnailMode && !modalActive && !hasActiveToast()) {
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

void ViewerApp::ensureSelectedThumbVisible(const int fbWidth, const int fbHeight) {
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

bool ViewerApp::allVisibleThumbsReady(const int fbWidth, const int fbHeight) const {
    if (thumbFiles.empty()) return true;
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    int firstVisibleRow = 0, lastVisibleRow = -1;
    m.visibleRowRange(thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        for (size_t idx = rowStart; idx < rowEnd; idx++) {
            if (!thumbAtlas.slots.find(idx).has_value() &&
                thumbFailedIndices.find(idx) == thumbFailedIndices.end()) {
                return false;
            }
        }
    }
    return true;
}

void ViewerApp::preloadVisibleThumbsBeforePresent(const int fbWidth, const int fbHeight, const int maxWaitMs) {
    if (thumbFiles.empty() || thumbAtlas.texture == nullptr) return;
    scheduleVisibleThumbnails(fbWidth, fbHeight);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxWaitMs);
    while (!allVisibleThumbsReady(fbWidth, fbHeight)) {
        while (pollAndUploadCompletedThumbs()) {
            // Drain all completed items immediately.
        }
        if (allVisibleThumbsReady(fbWidth, fbHeight)) break;
        if (!thumbCache.hasFastPendingWork()) break;
        if (std::chrono::steady_clock::now() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    while (pollAndUploadCompletedThumbs()) {
    }
}

void ViewerApp::scheduleVisibleThumbnails(const int fbWidth, const int fbHeight) {
    if (thumbFiles.empty()) return;
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    int firstVisibleRow = 0, lastVisibleRow = -1;
    m.visibleRowRange(thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
    if (lastVisibleRow < firstVisibleRow) return;

    size_t lastRowBegin = 0;
    m.rowRange(firstVisibleRow, thumbFiles.size(), thumbVisibleBegin, thumbVisibleEnd);
    m.rowRange(lastVisibleRow, thumbFiles.size(), lastRowBegin, thumbVisibleEnd);
    const size_t onScreen = thumbVisibleEnd - thumbVisibleBegin + 1;  // And the selected item.
    if (thumbAtlas.texture != nullptr) ensureThumbResourcesInitialized(onScreen);  // The window may have grown.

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

    auto inspectRow = [&](const int row, const uint64_t tick, std::vector<size_t>& outMissing) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        for (size_t idx = rowStart; idx < rowEnd; idx++) {
            if (thumbAtlas.slots.find(idx).has_value()) {
                thumbAtlas.slots.touch(idx, tick);
                continue;
            }
            if (thumbFailedIndices.find(idx) != thumbFailedIndices.end()) continue;
            outMissing.push_back(idx);
        }
    };

    // Touch lookahead rows with an earlier tick, then visible rows with the newest tick so LRU
    // eviction always preserves the visible page first, then adjacent pages. Only preload what fits next to
    // the visible page and the selected item.
    size_t room = thumbAtlas.slots.capacity() - std::min<size_t>(thumbAtlas.slots.capacity(), onScreen);
    thumbLookaheadTick = ++thumbLruTick;
    const auto inspectLookaheadRow = [&](const int row) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        const size_t count = rowEnd - std::min(rowStart, rowEnd);
        if (count > room) {
            room = 0;
            return;
        }
        room -= count;
        inspectRow(row, thumbLookaheadTick, missingLookahead);
    };
    for (int dist = 1; dist <= lookaheadRows; dist++) {
        const int belowRow = lastVisibleRow + dist;
        if (belowRow <= preLastRow) inspectLookaheadRow(belowRow);
        const int aboveRow = firstVisibleRow - dist;
        if (aboveRow >= preFirstRow) inspectLookaheadRow(aboveRow);
    }

    thumbVisibleTick = ++thumbLruTick;
    // Always prioritize the currently selected thumbnail first if it hasn't finished rendering yet.
    bool selectedQueuedFirst = false;
    if (thumbSelected < thumbFiles.size()) {
        if (thumbAtlas.slots.find(thumbSelected).has_value()) {
            thumbAtlas.slots.touch(thumbSelected, thumbVisibleTick);
        } else if (thumbFailedIndices.find(thumbSelected) == thumbFailedIndices.end()) {
            missingVisible.push_back(thumbSelected);
            selectedQueuedFirst = true;
        }
    }
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        inspectRow(row, thumbVisibleTick, missingVisible);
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

bool ViewerApp::pollAndUploadCompletedThumbs() {
    if (!thumbnailMode || thumbAtlas.texture == nullptr) return false;
    std::vector<CompletedThumb> ready;
    ready.reserve(16);
    if (thumbCache.pollCompleted(ready, 16) == 0) return false;

    bool changed = false;
    for (CompletedThumb& done : ready) {
        if (done.folderGeneration != thumbFolderGen) continue;
        if (done.failed || done.mips.empty() ||
            done.width <= 0 || done.height <= 0 ||
            done.width > ThumbCache::MAX_THUMB_DIM || done.height > ThumbCache::MAX_THUMB_DIM) {
            thumbFailedIndices.insert(done.fileIndex);
            changed = true;
            continue;
        }

        ThumbGpuSlot info;
        info.key = (done.fileIndex < thumbKeys.size()) ? thumbKeys[done.fileIndex] : std::string{};
        info.width = done.width;
        info.height = done.height;
        info.bottomIsLight = done.bottomIsLight;
        info.isFullFrameThumb = done.isFullFrameThumb;
        const std::string key = info.key;
        const bool onScreen = done.fileIndex == thumbSelected ||
                (done.fileIndex >= thumbVisibleBegin && done.fileIndex < thumbVisibleEnd);
        const std::optional<uint32_t> slot = thumbAtlas.slots.place(
                done.fileIndex, std::move(info), onScreen ? thumbVisibleTick : thumbLookaheadTick);
        if (!slot.has_value()) continue;  // No room next to what is on screen. It loads when scrolled to.

        if (shared != nullptr && !key.empty()) {
            shared->cacheColorMask(key, done.colorMask);
        }
        if (done.isFullFrameThumb && done.width > 0 && done.height > 0) {
            const float ar = std::clamp(
                    static_cast<float>(done.width) / static_cast<float>(done.height), 0.45f, 2.8f);
            if (shared != nullptr && !key.empty()) {
                shared->cacheAspectRatio(key, ar);
            }
            if (done.fileIndex < thumbAspectRatios.size() &&
                std::abs(thumbAspectRatios[done.fileIndex] - ar) > 0.02f) {
                thumbAspectRatios[done.fileIndex] = ar;
                thumbAspectGen++;
                cachedGalleryValid = false;
            }
        }

        uploadThumbPicture(*slot, std::move(done.mips));
        changed = true;
    }
    return changed;
}

void ViewerApp::stopVideoPreview() {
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

void ViewerApp::updateVideoHoverTarget(const int hitIndex) {
    if (!thumbnailMode || modalActive || openDropdown != ExplorerDropdownKind::None ||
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

void ViewerApp::tickVideoPreview() {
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
            if (const auto loaded = thumbAtlas.slots.find(videoPreviewFileIndex)) {
                const ThumbGpuSlot& gs = thumbAtlas.slots.at(*loaded);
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
            if (thumbAtlas.texture != nullptr &&
                fw > 0 && fh > 0 &&
                fw <= ThumbCache::MAX_THUMB_DIM && fh <= ThumbCache::MAX_THUMB_DIM) {
                uploadThumbPicture(thumbAtlas.videoPreviewSlot(), ThumbCache::buildMipChain(
                        videoPreviewFrameScratch.data(), fw, fh,
                        /*opaqueEdgeClamp=*/!videoPreviewIsAudio));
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

void ViewerApp::scrollNavToThumbTop(const float desiredThumbY0) {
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

void ViewerApp::scrollGridToThumbTop(const float desiredThumbY0) {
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

void ViewerApp::rebuildThumbGridMesh(const int fbWidth, const int fbHeight) {
    if (thumbAtlas.texture == nullptr) return;
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    thumbScrollY = std::clamp(thumbScrollY, 0.0, m.maxScrollY);
    currentVisibleCaptions.clear();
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

    // Draws the picture in a slot. The coordinates run from 0 to 1 over the 512 px a picture can take up.
    const auto appendPicture = [&](
            const float x0, const float y0, const float x1, const float y1,
            const float u0, const float v0, const float u1, const float v1,
            const uint32_t slot) {
        constexpr float kDim = static_cast<float>(ThumbCache::MAX_THUMB_DIM);
        // Stay far enough from the edges that smoothing never mixes in the picture next to it. Smaller copies are
        // coarser, so they need more distance.
        const float texelsPerPixel = std::max((u1 - u0) / std::max(x1 - x0, 1.0f), (v1 - v0) / std::max(y1 - y0, 1.0f)) * kDim;
        const float mip = std::max(static_cast<float>(thumbAtlas.firstMip), std::ceil(std::log2(std::max(texelsPerPixel, 1.0f))));
        const float edge = 0.5f * std::exp2(mip) / kDim;
        const ThumbAtlas::Spot spot = thumbAtlas.spotOf(slot);
        const float side = static_cast<float>(ThumbAtlasSize::picturesPerSide(thumbAtlas.firstMip));
        const auto u = [&](const float v) { return (static_cast<float>(spot.column) + std::clamp(v, edge, 1.0f - edge)) / side; };
        const auto v = [&](const float t) { return (static_cast<float>(spot.row) + std::clamp(t, edge, 1.0f - edge)) / side; };
        appendQuad(x0, y0, x1, y1, 1.0f, 1.0f, 1.0f, u(u0), v(v0), u(u1), v(v1), static_cast<float>(spot.layer), 1.0f);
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
                const std::optional<uint32_t> loadedSlot = thumbAtlas.slots.find(idx);
                const bool loaded = loadedSlot.has_value();
                const bool useVideoPreview = (videoPreviewActive && videoPreviewHasFrame &&
                        idx == videoPreviewFileIndex && videoPreviewW > 0 && videoPreviewH > 0);
                const bool isNonImage = isThumbDirectory(idx) || !FolderIndex::isSupportedImageExtension(thumbFiles[idx]);
                bool bottomLight = !explorerTheme.darkMode;

                if (!loaded && !useVideoPreview) {
                    const float drawS = std::min(cellW, cellH);
                    const float drawX = cellX + (cellW - drawS) * 0.5f;
                    const float drawY = cellY + (cellH - drawS) * 0.5f;
                    const float u0 = 0.5f * invAtlas;
                    const float v0 = 0.5f * invAtlas;
                    const float u1 = (static_cast<float>(ThumbCache::MAX_THUMB_DIM) - 0.5f) * invAtlas;
                    const float v1 = u1;
                    appendPicture(
                            drawX, drawY, drawX + drawS, drawY + drawS,
                            u0, v0, u1, v1,
                            failed ? thumbAtlas.failedSlot() : thumbAtlas.loadingSlot());
                    bottomLight = !explorerTheme.darkMode;
                }

                if (loaded || useVideoPreview) {
                    const uint32_t slot = useVideoPreview ? thumbAtlas.videoPreviewSlot() : *loadedSlot;
                    const ThumbGpuSlot info = loaded ? thumbAtlas.slots.at(*loadedSlot) : ThumbGpuSlot{};
                    const int srcW = useVideoPreview ? videoPreviewW : info.width;
                    const int srcH = useVideoPreview ? videoPreviewH : info.height;
                    const bool isSlotFullFrame = useVideoPreview ? !videoPreviewIsAudio : info.isFullFrameThumb;
                    const bool slotBottomIsLight = info.bottomIsLight;
                    bottomLight = !explorerTheme.darkMode;
                    if (srcW > 0 && srcH > 0) {
                        const float texW = static_cast<float>(srcW);
                        const float texH = static_cast<float>(srcH);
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
                            const float maxU = std::max(0.5f, texW - 0.5f);
                            const float maxV = std::max(0.5f, texH - 0.5f);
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
                            u0 = std::clamp(cropX0, 0.5f, maxU) * invAtlas;
                            v0 = std::clamp(cropY0, 0.5f, maxV) * invAtlas;
                            u1 = std::clamp(cropX0 + cropW, 0.5f, maxU) * invAtlas;
                            v1 = std::clamp(cropY0 + cropH, 0.5f, maxV) * invAtlas;
                        } else if (isFullFrameMedia) {
                            drawW = cellW;
                            drawH = cellH;
                            drawX = cellX;
                            drawY = cellY;

                            const float side = std::min(texW, texH);
                            const float cropX0 = (texW - side) * 0.5f;
                            const float cropY0 = (texH - side) * 0.5f;
                            const float maxU = std::max(0.5f, texW - 0.5f);
                            const float maxV = std::max(0.5f, texH - 0.5f);
                            u0 = std::clamp(cropX0, 0.5f, maxU) * invAtlas;
                            v0 = std::clamp(cropY0, 0.5f, maxV) * invAtlas;
                            u1 = std::clamp(cropX0 + side, 0.5f, maxU) * invAtlas;
                            v1 = std::clamp(cropY0 + side, 0.5f, maxV) * invAtlas;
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
                            u0 = 0.5f * invAtlas;
                            v0 = 0.5f * invAtlas;
                            u1 = (texW - 0.5f) * invAtlas;
                            v1 = (texH - 0.5f) * invAtlas;
                        }

                        // Only flip caption text contrast based on thumbnail brightness when the
                        // drawn graphic actually reaches behind the bottom caption strip.
                        const float captionTopY = cellY + cellH - 24.0f;
                        if (isFullFrameMedia || (drawY + drawH) > captionTopY) {
                            bottomLight = slotBottomIsLight;
                        }

                        appendPicture(
                                drawX, drawY, drawX + drawW, drawY + drawH,
                                u0, v0, u1, v1,
                                slot);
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

bool ViewerApp::filenameMatchesQuery(const std::filesystem::path& p, const std::string& lowerQuery) {
    if (lowerQuery.empty()) return true;
    std::string name = utf8FromPath(p.filename());
    for (char& ch : name) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return name.find(lowerQuery) != std::string::npos;
}

bool ViewerApp::isAnimatedCandidateExtension(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return ext == ".gif" || ext == ".webp";
}

bool ViewerApp::ensureOrientationsCachedForFolder() {
    if (shared == nullptr) return true;
    std::vector<std::filesystem::path> files = folderIndex.allFiles();
    std::erase_if(files, [&](const std::filesystem::path& p) { return shared->aspectRatioCache.count(contentKey(p)) > 0; });
    std::vector<float> ratios(files.size(), 0.0f);
    const bool finished = scanFilesInBackground("Checking Image Shapes", "Checking", files,
            [&](const size_t i, const std::atomic<bool>&) {
                int w = 0, h = 0, ch = 0;
                if (probeImageDimensions(files[i], w, h, ch)) ratios[i] = static_cast<float>(w) / static_cast<float>(h);
            },
            FILTER_PROGRESS_DELAY_MS);
    for (size_t i = 0; i < files.size(); i++) {
        if (ratios[i] > 0.0f) shared->cacheAspectRatio(contentKey(files[i]), std::clamp(ratios[i], 0.45f, 2.8f));
    }
    return finished;
}

bool ViewerApp::ensureColorMasksCachedForFolder() {
    if (shared == nullptr) return true;
    std::vector<std::filesystem::path> files = folderIndex.allFiles();
    std::erase_if(files, [&](const std::filesystem::path& p) { return shared->colorMaskCache.count(contentKey(p)) > 0; });
    std::vector<std::optional<uint16_t>> masks(files.size());
    const bool finished = scanFilesInBackground("Checking Image Colors", "Checking", files,
            [&](const size_t i, const std::atomic<bool>&) {
                // The saved thumbnail is much quicker to read than the image itself.
                const std::filesystem::path thumb = thumb_disk_cache::pathFor(files[i]);
                LoadedImage img;
                if (thumb_disk_cache::isFresh(thumb, files[i])) img = decodeImageFile(thumb);
                if (img.pixels == nullptr && !platform::isCloudOnlyFile(files[i])) img = decodeImageFile(files[i]);
                if (img.pixels != nullptr) masks[i] = computeDominantColorMask(img.pixels, img.width, img.height);
            },
            FILTER_PROGRESS_DELAY_MS);
    for (size_t i = 0; i < files.size(); i++) {
        if (masks[i].has_value()) shared->cacheColorMask(contentKey(files[i]), *masks[i]);
    }
    return finished;
}

void ViewerApp::applyOrientationFilter(const ExplorerOrientationFilter filter) {
    if (filter != ExplorerOrientationFilter::Any && !ensureOrientationsCachedForFolder()) return;
    thumbFilterOrient = filter;
    similarReviewActive = false;
    applyActiveFiltersAndRefresh(true);
}

void ViewerApp::applyColorFilter(const int color) {
    if (color != 0 && !ensureColorMasksCachedForFolder()) return;
    thumbFilterColor = color;
    similarReviewActive = false;
    applyActiveFiltersAndRefresh(true);
}

void ViewerApp::applyActiveFiltersAndRefresh(const bool resetScroll) {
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

void ViewerApp::clearAllFilters(const bool refresh) {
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
    similarLowerRes.clear();
    similarGroupCount = 0;
    if (hadAny && refresh && thumbnailMode) {
        applyActiveFiltersAndRefresh(true);
    }
}

void ViewerApp::syncThumbFilesFromFolderIndex(
        const std::optional<std::filesystem::path>& focusPath,
        const size_t fallbackIndex) {
    if (pendingAsyncTabReload) return;  // The new list isn't there yet, and asking for it would freeze the window.
    stopVideoPreview();
    folderWriteTimes = folderIndex.writeTimes();
    std::string lowerQuery = searchInput.text;
    for (char& ch : lowerQuery) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }

    std::vector<std::filesystem::path> dirs;
    std::vector<std::filesystem::path> imgs;
    std::vector<std::filesystem::path> others;

    if (similarReviewActive) {
        std::error_code ec;
        for (const auto& p : similarGroupedPaths) {
            if (std::filesystem::exists(p, ec) && !ec && filenameMatchesQuery(p, lowerQuery)) {
                imgs.push_back(p);
            }
            ec.clear();
        }
    } else {
        dirs = folderIndex.allDirectories();
        imgs = folderIndex.allFiles();
        others = folderIndex.allOtherFiles();

        if (thumbFavoritesOnly) {
            reloadFavoritesIfChanged();
            std::vector<std::filesystem::path> filtered;
            filtered.reserve(imgs.size());
            for (auto& f : imgs) {
                if (favorites.contains(f)) {
                    filtered.push_back(std::move(f));
                }
            }
            if (filtered.empty()) {
                thumbFavoritesOnly = false;
                showToast("Favorites Cleared", "No favorites remain in this folder.", ModalTone::Warning);
            } else {
                dirs.clear();
                others.clear();
                imgs = std::move(filtered);
            }
        }

        if (thumbFilterType == ExplorerFilterType::Images) {
            dirs.clear();
            others.clear();
        } else if (thumbFilterType == ExplorerFilterType::Videos) {
            dirs.clear();
            imgs.clear();
            std::vector<std::filesystem::path> vids;
            for (auto& o : others) {
                if (isSupportedVideoExtension(o)) vids.push_back(std::move(o));
            }
            others = std::move(vids);
        } else if (thumbFilterType == ExplorerFilterType::Animated) {
            dirs.clear();
            others.clear();
            std::vector<std::filesystem::path> anims;
            for (auto& f : imgs) {
                if (isAnimatedCandidateExtension(f)) anims.push_back(std::move(f));
            }
            imgs = std::move(anims);
        } else if (thumbFilterType == ExplorerFilterType::Folders) {
            imgs.clear();
            others.clear();
        }

        if (thumbFilterOrient != ExplorerOrientationFilter::Any && shared != nullptr) {
            dirs.clear();
            others.clear();
            std::vector<std::filesystem::path> shaped;
            for (auto& f : imgs) {
                const auto it = shared->aspectRatioCache.find(contentKey(f));
                if (it == shared->aspectRatioCache.end()) continue;
                const float ar = it->second;
                const bool match =
                        (thumbFilterOrient == ExplorerOrientationFilter::Landscape && ar > 1.08f) ||
                        (thumbFilterOrient == ExplorerOrientationFilter::Portrait && ar < 0.92f) ||
                        (thumbFilterOrient == ExplorerOrientationFilter::Square && ar >= 0.92f && ar <= 1.08f);
                if (match) shaped.push_back(std::move(f));
            }
            imgs = std::move(shaped);
        }

        if (thumbFilterColor >= 1 && thumbFilterColor <= 9 && shared != nullptr) {
            dirs.clear();
            const uint16_t wantBit = static_cast<uint16_t>(1u << (thumbFilterColor - 1));
            std::vector<std::filesystem::path> coloredImgs;
            for (auto& f : imgs) {
                const auto it = shared->colorMaskCache.find(contentKey(f));
                if (it != shared->colorMaskCache.end() && (it->second & wantBit) != 0) {
                    coloredImgs.push_back(std::move(f));
                }
            }
            imgs = std::move(coloredImgs);
            std::vector<std::filesystem::path> coloredOthers;
            for (auto& o : others) {
                const auto it = shared->colorMaskCache.find(contentKey(o));
                if (it != shared->colorMaskCache.end() && (it->second & wantBit) != 0) {
                    coloredOthers.push_back(std::move(o));
                }
            }
            others = std::move(coloredOthers);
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
            filterByName(imgs);
            filterByName(others);
        }
    }
    const size_t newDirCount = dirs.size();
    const std::filesystem::path prevFocus = focusedThumbPath();

    std::vector<std::filesystem::path> combined;
    combined.reserve(dirs.size() + imgs.size() + others.size());
    for (auto& d : dirs) combined.push_back(std::move(d));
    for (auto& f : imgs) combined.push_back(std::move(f));
    for (auto& o : others) combined.push_back(std::move(o));

    std::vector<std::string> keys;
    keys.reserve(combined.size());
    for (const std::filesystem::path& path : combined) keys.push_back(contentKey(path));

    if (keys != thumbKeys || combined != thumbFiles || newDirCount != thumbDirCount) {
        std::unordered_set<std::string> failedKeys;
        for (const size_t oldIdx : thumbFailedIndices) {
            if (oldIdx < thumbKeys.size()) failedKeys.insert(thumbKeys[oldIdx]);
        }

        thumbFolderGen++;
        thumbFiles = std::move(combined);
        thumbKeys = std::move(keys);
        thumbFilenamesUtf8.clear();
        thumbDirCount = newDirCount;
        thumbFailedIndices.clear();
        for (size_t i = 0; i < thumbKeys.size(); i++) {
            if (failedKeys.count(thumbKeys[i]) > 0) thumbFailedIndices.insert(i);
        }
        thumbAtlas.slots.setFiles(thumbKeys, ++thumbLruTick);
        thumbCache.setFolder(thumbFolderGen, thumbFiles);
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
    }
}

void ViewerApp::applySortOrder(const FolderSortOrder order) {
    if (folderIndex.sortOrder() == order) return;
    const std::filesystem::path prevItemPath = focusedThumbPath();
    const std::filesystem::path focusImgPath = activeContextFilePath();
    const std::optional<std::filesystem::path> focusImg =
            focusImgPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusImgPath);
    folderIndex.setSortOrder(order, focusImg);
    prefetcher.requestNeighbors();
    if (thumbnailMode) {
        const std::optional<std::filesystem::path> thumbFocus =
                prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
        syncThumbFilesFromFolderIndex(thumbFocus, thumbSelected);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        needsRender = true;
    }
    saveSettings();
    log(std::string("Sort order: ") + (order == FolderSortOrder::LastModified ? "Last Modified" : "Name"));
}

void ViewerApp::cycleSortOrder() {
    const FolderSortOrder next = (folderIndex.sortOrder() == FolderSortOrder::LastModified)
            ? FolderSortOrder::Name
            : FolderSortOrder::LastModified;
    applySortOrder(next);
}

void ViewerApp::navigateThumbnailDirectory(
        const std::filesystem::path& dirPath,
        const std::optional<std::filesystem::path>& focusChildPath,
        const bool recordHistory,
        const std::optional<double> restoreScrollY,
        const int maxPreloadMs) {
    if (activeWindow() == nullptr) return;
    const std::filesystem::path cleanDir = resolveFullPath(stripTrailingSeparators(dirPath));
    std::error_code ec;
    if (!std::filesystem::is_directory(cleanDir, ec) || ec) {
        showToast("Folder Not Found", utf8FromPath(cleanDir), ModalTone::Warning, 3000);
        return;
    }

    const std::filesystem::path prevDir = activeFolderPath();
    if (recordHistory && !prevDir.empty() && !pathsEqual(prevDir, cleanDir) && !explorerTabs.empty()) {
        ExplorerTab& tab = explorerTabs[activeTabIndex];
        tab.backHistory.push_back(prevDir);
        tab.forwardHistory.clear();
    }

    stopSlideshow(false);
    clearAllFilters(/*refresh=*/false);
    closeDropdown();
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

    showFolderWhenRead(focusChildPath, restoreScrollY);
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

void ViewerApp::navigateBackInTab() {
    if (!thumbnailMode || explorerTabs.empty()) {
        navigateToParentFolder();
        return;
    }
    ExplorerTab& tab = explorerTabs[activeTabIndex];
    const std::filesystem::path curDir = activeFolderPath();
    if (const std::filesystem::path target = takeExistingFolder(tab.backHistory, curDir); !target.empty()) {
        if (!curDir.empty()) tab.forwardHistory.push_back(curDir);
        navigateThumbnailDirectory(target, std::nullopt, /*recordHistory=*/false);
    } else {
        navigateToParentFolder();
    }
}

void ViewerApp::navigateForwardInTab() {
    if (!thumbnailMode || explorerTabs.empty()) return;
    ExplorerTab& tab = explorerTabs[activeTabIndex];
    if (tab.forwardHistory.empty()) return;
    const std::filesystem::path curDir = activeFolderPath();
    const std::filesystem::path target = takeExistingFolder(tab.forwardHistory, curDir);
    if (target.empty()) {
        showToast("Folder Not Found", "The next folder no longer exists.", ModalTone::Warning, 2500);
        uiDirty = true;
        needsRender = true;
        return;
    }
    if (!curDir.empty()) tab.backHistory.push_back(curDir);
    navigateThumbnailDirectory(target, std::nullopt, /*recordHistory=*/false);
}

void ViewerApp::openNewExplorerTab(const std::filesystem::path& dirPath) {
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

void ViewerApp::switchExplorerTab(const size_t idx) {
    if (!thumbnailMode || idx >= explorerTabs.size() || idx == activeTabIndex) return;
    syncActiveTabState(activeFolderPath());
    activeTabIndex = idx;
    const ExplorerTab& tab = explorerTabs[activeTabIndex];
    const std::optional<std::filesystem::path> focus = tab.selectedPath.empty()
            ? std::nullopt
            : std::optional<std::filesystem::path>(tab.selectedPath);
    navigateThumbnailDirectory(nearestExistingFolder(tab.directory), focus, false, tab.scrollY, /*maxPreloadMs=*/450);
}

void ViewerApp::closeExplorerTab(const size_t idx, const int maxPreloadMs) {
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
        navigateThumbnailDirectory(nearestExistingFolder(tab.directory), focus, false, tab.scrollY, maxPreloadMs);
    } else {
        uiDirty = true;
        needsRender = true;
    }
}

void ViewerApp::cancelTabDrag() {
    if (!tabDragging) return;
    tabDragging = false;
    tabDragOffsetX = 0.0f;
    windowHost.setMouseCapture(activeSlot, false);
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::detachTabToNewWindow(const size_t idx, const float clientDropX, const float clientDropY) {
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
    req.sortOrder = folderIndex.sortOrder();
    shared->pendingTearOff = std::move(req);
}

void ViewerApp::toggleExplorerChrome() {
    if (!thumbnailMode) return;
    explorerChromeVisible = !explorerChromeVisible;
    saveSettings();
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

void ViewerApp::toggleThumbCaptions() {
    if (!thumbnailMode) return;
    thumbCaptionsVisible = !thumbCaptionsVisible;
    saveSettings();
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::setThumbGalleryMode(const bool enabled) {
    if (!thumbnailMode || thumbGalleryMode == enabled) return;
    thumbGalleryMode = enabled;
    cachedGalleryValid = false;
    if (thumbGalleryMode) {
        populateThumbAspectRatios(/*probeUncachedImages=*/true);
    }
    saveSettings();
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

void ViewerApp::setThumbCellSizePreset(const int px) {
    if (!thumbnailMode) return;
    const int clamped = std::clamp(px, 96, 512);
    if (thumbLayout.cellSize == clamped) return;
    thumbLayout.cellSize = clamped;
    cachedGalleryValid = false;
    saveSettings();
    const bool newAtlas = ensureThumbResourcesInitialized();
    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
    if (newAtlas) preloadVisibleThumbsBeforePresent(active().viewportWidth, active().viewportHeight, 250);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::closeDropdown() {
    if (openDropdown == ExplorerDropdownKind::None) return;
    openDropdown = ExplorerDropdownKind::None;
    explorerState.openDropdown = ExplorerDropdownKind::None;
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::setOpenDropdown(const ExplorerDropdownKind kind) {
    if (openDropdown == kind) return;
    if (kind != ExplorerDropdownKind::None) {
        stopVideoPreview();
    }
    openDropdown = kind;
    explorerState.openDropdown = kind;
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::toggleExplorerMaximize() {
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

void ViewerApp::refreshSystemTheme() {
    explorerTheme = ExplorerTheme::fromWindowsSystem();
    applyBackgroundClearColors();
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::beginAsyncFolderLoad(
        const std::optional<std::filesystem::path>& focusPath, const std::optional<double> scrollY) {
    stopVideoPreview();
    pendingAsyncTabReload = true;
    pendingAsyncTabFocus = focusPath;
    pendingAsyncTabScrollY = scrollY;
    thumbFiles.clear();
    thumbKeys.clear();
    thumbFilenamesUtf8.clear();
    thumbFailedIndices.clear();
    thumbSelection.clear();
    thumbSelected = 0;
    thumbDirCount = 0;
    thumbAtlas.slots.setFiles({}, ++thumbLruTick);
    thumbCache.setFolder(++thumbFolderGen, {});
    populateThumbAspectRatios(/*probeUncachedImages=*/false);
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::showFolderWhenRead(
        const std::optional<std::filesystem::path>& focusPath, const std::optional<double> scrollY) {
    if (folderIndex.waitUntilReady(FOLDER_LOAD_WAIT)) {
        pendingAsyncTabReload = false;
        syncThumbFilesFromFolderIndex(focusPath, 0);
    } else {
        beginAsyncFolderLoad(focusPath, scrollY);
    }
}

std::string ViewerApp::contentKey(const std::filesystem::path& path) const {
    std::string key = utf8FromPath(path);
    if (const auto it = folderWriteTimes.find(path.native()); it != folderWriteTimes.end()) {
        key += '|' + std::to_string(it->second.time_since_epoch().count());
    }
    return key;
}

// Hands the grid of this window's active tab over to another window: the loaded thumbnails, file list,
// selection, scroll position and filters. The two windows swap textures, so nothing has to load again.
void ViewerApp::copyThumbGridTo(ViewerApp& target) {
    std::swap(target.thumbAtlas, thumbAtlas);
    target.thumbMaterialInstance->setParameter("thumbs", target.thumbAtlas.texture, thumbArraySampler());
    if (thumbAtlas.texture != nullptr) {
        thumbMaterialInstance->setParameter("thumbs", thumbAtlas.texture, thumbArraySampler());
    } else {
        thumbGridMesh.hide(scene);  // Until a new texture is made for it.
    }

    target.thumbFolderGen++;
    target.thumbFiles = thumbFiles;
    target.thumbKeys = thumbKeys;
    target.folderWriteTimes = folderWriteTimes;
    target.thumbFilenamesUtf8 = thumbFilenamesUtf8;
    target.thumbAspectRatios = thumbAspectRatios;
    target.thumbDirCount = thumbDirCount;
    target.thumbSelected = thumbSelected;
    target.thumbSelection = thumbSelection;
    target.thumbScrollY = thumbScrollY;
    target.thumbFailedIndices = thumbFailedIndices;
    target.thumbLruTick = thumbLruTick;

    target.searchInput = searchInput;
    target.searchFocused = false;
    target.searchDragSelecting = false;
    target.searchInput.clearSelectionTo(target.searchInput.text.size());
    target.thumbFavoritesOnly = thumbFavoritesOnly;
    target.thumbFilterType = thumbFilterType;
    target.thumbFilterOrient = thumbFilterOrient;
    target.thumbFilterColor = thumbFilterColor;
    target.similarReviewActive = similarReviewActive;
    target.similarGroupedPaths = similarGroupedPaths;
    target.similarLowerRes = similarLowerRes;
    target.similarGroupCount = similarGroupCount;

    if (target.thumbAspectRatios.size() != target.thumbFiles.size()) {
        target.populateThumbAspectRatios(/*probeUncachedImages=*/target.thumbGalleryMode);
    } else {
        target.thumbAspectGen++;
        target.cachedGalleryValid = false;
    }

    // The texture this window got in return holds other pictures, so match them to its files again.
    thumbAtlas.slots.setFiles(thumbKeys, ++thumbLruTick);
    thumbFailedIndices.clear();
}

void ViewerApp::refreshCurrentFolder() {
    const std::filesystem::path dir = activeFolderPath();
    if (dir.empty()) return;
    const std::filesystem::path prevFocus = focusedThumbPath();
    // Manual Refresh reloads every thumbnail in the folder.
    thumbAtlas.slots.forgetCurrentFolder();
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
    if (thumbnailMode && !folderIndex.waitUntilReady(FOLDER_LOAD_WAIT)) {
        beginAsyncFolderLoad(focusOpt, thumbScrollY);
        return;
    }
    pendingAsyncTabReload = false;
    syncThumbFilesFromFolderIndex(focusOpt, thumbSelected);
    // Always bump generation and re-register with thumbCache even when the file list is unchanged
    // so cleared GPU slots are re-decoded cleanly and scheduleVisibleThumbnails() never early-returns.
    thumbFolderGen++;
    thumbCache.setFolder(thumbFolderGen, thumbFiles);
    populateThumbAspectRatios(/*probeUncachedImages=*/thumbGalleryMode);
    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
    showToast("Refreshed", "Folder contents reloaded", ModalTone::Positive);
}

void ViewerApp::navigateToParentFolder() {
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

void ViewerApp::enterThumbnailMode() {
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
    preloadVisibleThumbsBeforePresent(targetRect.width, targetRect.height, 380);
    setSceneMode(true);
    swapToStandby(targetRect, std::nullopt);
    log("Entered Explorer/Thumbnail mode: " + utf8FromPath(activeFolderPath())
            + " (items=" + std::to_string(thumbFiles.size())
            + ", dirs=" + std::to_string(thumbDirCount) + ")");
}

void ViewerApp::exitThumbnailModeAndOpenSelected(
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
        req.thumbCellSize = thumbLayout.cellSize;
        req.navPaneWidthDip = navPaneWidthDip;
        req.chromeVisible = explorerChromeVisible;
        req.captionsVisible = thumbCaptionsVisible;
        req.galleryMode = thumbGalleryMode;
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

std::filesystem::path ViewerApp::focusedThumbPath() const {
    return thumbSelected < thumbFiles.size() ? thumbFiles[thumbSelected] : std::filesystem::path{};
}

std::optional<size_t> ViewerApp::activeThumbIndex() const {
    if (thumbSelection.empty()) return std::nullopt;
    if (thumbSelected < thumbFiles.size() && thumbSelection.contains(thumbFiles[thumbSelected])) return thumbSelected;
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (thumbSelection.contains(thumbFiles[i])) return i;
    }
    return std::nullopt;
}

void ViewerApp::selectAllThumbnails() {
    thumbSelection.selectAll(thumbFiles);
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::clearThumbSelection() {
    if (thumbSelection.empty()) return;
    thumbSelection.clear();
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ViewerApp::selectThumbnailIndex(const size_t newIndex, const bool scrollToShow, const SelectMode mode) {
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

void ViewerApp::handleThumbNavigation() {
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

void ViewerApp::openDirectoryInThumbnails(const std::filesystem::path& dirPath) {
    const std::filesystem::path cleanDir = stripTrailingSeparators(dirPath);
    FolderIndex probe;
    probe.setSortOrder(folderIndex.sortOrder());
    probe.setDirectory(cleanDir);
    if (probe.allDirectories().empty() && probe.allFiles().empty() && probe.allOtherFiles().empty()) {
        showUserMessage("No supported files or folders found in: " + utf8FromPath(cleanDir), true);
        return;
    }
    navigateThumbnailDirectory(cleanDir);
}
