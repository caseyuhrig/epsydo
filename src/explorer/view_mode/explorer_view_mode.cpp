#include "explorer/view_mode/explorer_view_mode.hpp"
#include "explorer/explorer_window.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

void ExplorerViewMode::onTick(ExplorerWindow& app) {
    app.thumbGrid.handleNavigation();
    if (app.thumbGrid.pollAndUploadCompleted()) {
        app.thumbGridDirty = true;
        app.needsRender = true;
    }
    app.thumbGrid.tickVideoPreview();
}

void ExplorerViewMode::onExternalFolderChange(ExplorerWindow& app) {
    if (app.modals.isTransferInProgress()) return;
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
        app.nav.navigateDirectory(fallback, std::nullopt, /*recordHistory=*/false);
        return;
    }

    const std::filesystem::path prevItemPath = app.thumbGrid.focusedPath();
    const std::filesystem::path prevImgFocus = app.activeContextFilePath();
    const std::optional<std::filesystem::path> focus =
            prevImgFocus.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevImgFocus);
    app.folderIndex.refresh(focus);
    const std::vector<std::filesystem::path> latestDirs = app.folderIndex.allDirectories();
    const std::vector<std::filesystem::path> latest = app.folderIndex.allFiles();
    const std::vector<std::filesystem::path> latestOther = app.folderIndex.allOtherFiles();
    app.favorites.reloadIfChanged();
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
    app.filters.syncThumbFilesFromFolderIndex(thumbFocus, app.thumbSelected);
    if (anySlotInvalidated) {
        // Ensure invalidated or newly writable files are re-scheduled even when the filename list is unchanged.
        app.thumbFolderGen++;
        for (auto& gs : app.thumbGpuSlots) {
            if (gs.occupied) gs.folderGeneration = app.thumbFolderGen;
        }
        app.thumbCache.setFolder(app.thumbFolderGen, app.thumbFiles);
        app.nav.scheduleMediaArtForCurrentFolder();
        app.cachedGalleryValid = false;
    }
    app.thumbGrid.ensureSelectedVisible(app.active().viewportWidth, app.active().viewportHeight);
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
        const WindowRect fallback = NavigationController::defaultExplorerWindowRect(monitor);
        const int w = std::clamp(cur.width > 0 ? cur.width : fallback.width, MIN_WINDOW_SIZE, workW);
        const int h = std::clamp(cur.height > 0 ? cur.height : fallback.height, MIN_WINDOW_SIZE, workH);
        const int x = std::clamp(cur.x, workX, std::max(workX, workX + workW - w));
        const int y = std::clamp(cur.y, workY, std::max(workY, workY + workH - h));
        targetRect = WindowRect{x, y, w, h};
    } else {
        targetRect = centeredThumbWindowRect(app.thumbFiles.size(), monitor, app.thumbLayout);
    }
    app.thumbGrid.ensureSelectedVisible(targetRect.width, targetRect.height);
    app.thumbQueueDirty = true;
    app.thumbGridDirty = true;
    app.uiDirty = true;
    app.renderer.swapToStandby(targetRect, std::nullopt);
}

void ExplorerViewMode::onDeleteAction(ExplorerWindow& app) {
    app.fileOps.confirmAndDelete(app.thumbSelection.inOrder(app.thumbFiles));
}

void ExplorerViewMode::onScroll(ExplorerWindow& app, double, const double yoffset) {
    GLFWwindow* window = app.activeWindow();
    const bool ctrlHeld = platform::isControlKeyDown() ||
            glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
            glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS;
    if (ctrlHeld) {
        app.pendingThumbScrollDelta = 0.0;
        app.commands.enqueue(WindowCommand::withDelta(
                WindowCommandKind::AdjustThumbSize, (yoffset > 0.0) ? 24 : -24));
        return;
    }
    if (app.hoverPreview.isActive() && app.hoverPreview.isAudio() && app.shared != nullptr) {
        const int step = (yoffset > 0.0) ? 5 : -5;
        const int nextVol = std::clamp(app.shared->audioHoverVolume + step, 0, 100);
        app.shared->setAudioHoverVolume(nextVol);
        app.hoverPreview.adjustAudioVolume(static_cast<float>(nextVol) / 100.0f);
        const std::string volMsg = (nextVol == 0)
                ? "Muted (0%)"
                : (std::to_string(nextVol) + "%");
        app.modals.showToast("Audio Volume", volMsg, ModalTone::Info, 1100, /*playChime=*/false);
        return;
    }
    double cx = 0.0, cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    const UiTreeView& navTree = *app.controls.navTree;
    if (app.explorerChromeVisible &&
        navTree.bounds().valid() &&
        navTree.bounds().contains(static_cast<float>(cx), static_cast<float>(cy))) {
        const float step = std::max(28.0f, navTree.rowHeight * 2.5f);
        const float next = std::clamp(
                app.navScrollY - static_cast<float>(yoffset) * step,
                0.0f, navTree.maxScrollY);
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
    if (app.filters.searchFocused) {
        if (action != GLFW_PRESS && action != GLFW_REPEAT) return;
        const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
        if (action == GLFW_PRESS && key == GLFW_KEY_ESCAPE) {
            app.filters.searchInput.text.clear();
            app.filters.searchInput.caretByte = 0;
            app.filters.searchInput.selAnchorByte = 0;
            app.filters.searchFocused = false;
            app.filters.searchDragSelecting = false;
            app.filters.applyAndRefresh(true);
            return;
        }
        if (action == GLFW_PRESS && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)) {
            app.filters.searchFocused = false;
            app.filters.searchDragSelecting = false;
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (action == GLFW_PRESS && ctrlOnly && key == GLFW_KEY_F) {
            app.filters.searchInput.selectAll();
            app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_A) {
            app.filters.searchInput.selectAll();
            app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_C) {
            if (app.filters.searchInput.hasSelection()) {
                platform::copyTextToClipboard(app.activeWindow(), app.filters.searchInput.selectedText());
            }
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_X) {
            if (app.filters.searchInput.hasSelection()) {
                platform::copyTextToClipboard(app.activeWindow(), app.filters.searchInput.selectedText());
                if (app.filters.searchInput.deleteSelection()) {
                    app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
                    app.filters.applyAndRefresh(true);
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
                if (app.filters.searchInput.insertUtf8(clean)) {
                    app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
                    app.filters.applyAndRefresh(true);
                }
            }
            return;
        }
        if (key == GLFW_KEY_BACKSPACE) {
            if (app.filters.searchInput.backspace()) {
                app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
                app.filters.applyAndRefresh(true);
            }
            return;
        }
        if (key == GLFW_KEY_DELETE) {
            if (app.filters.searchInput.deleteForward()) {
                app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
                app.filters.applyAndRefresh(true);
            }
            return;
        }
        if (key == GLFW_KEY_LEFT) {
            app.filters.searchInput.moveCaretLeft(shift);
            app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (key == GLFW_KEY_RIGHT) {
            app.filters.searchInput.moveCaretRight(shift);
            app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (key == GLFW_KEY_HOME) {
            app.filters.searchInput.moveCaretHome(shift);
            app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
            app.uiDirty = true;
            app.needsRender = true;
            return;
        }
        if (key == GLFW_KEY_END) {
            app.filters.searchInput.moveCaretEnd(shift);
            app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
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
                app.modals.closeDropdown();
                app.filters.searchFocused = true;
                app.filters.searchDragSelecting = false;
                app.filters.ignoreNextSearchSlash = (key == GLFW_KEY_SLASH);
                app.filters.searchInput.selectAll();
                app.filters.searchCaretEpoch = std::chrono::steady_clock::now();
                app.uiDirty = true;
                app.needsRender = true;
                return;
            }
        }
    }

    if (app.commands.handleSharedViewKey(key, action, mods)) return;

    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_F && noMods) {
            app.commands.enqueue(WindowCommandKind::ToggleFavoritesFilter);
            return;
        }
        if (key == GLFW_KEY_N && ctrlOnly) {
            app.nav.openFolderInNewWindow(app.activeFolderPath());
            return;
        }
        if ((key == GLFW_KEY_N && noMods) || (key == GLFW_KEY_F9 && noMods)) {
            app.commands.enqueue(WindowCommandKind::ToggleExplorerChrome);
            return;
        }
        if (key == GLFW_KEY_C && noMods) {
            app.commands.enqueue(WindowCommandKind::ToggleCaptions);
            return;
        }
        if (key == GLFW_KEY_G && noMods) {
            app.commands.enqueue(WindowCommandKind::ToggleGalleryMode);
            return;
        }
        if (key == GLFW_KEY_A && ctrlOnly) {
            app.thumbGrid.selectAll();
            return;
        }
        if (key == GLFW_KEY_T && ctrlOnly) {
            app.commands.enqueue(WindowCommandKind::NewTab);
            return;
        }
        if (key == GLFW_KEY_W && ctrlOnly) {
            app.commands.enqueue(WindowCommandKind::CloseTab);
            return;
        }
        if (key == GLFW_KEY_TAB && (mods & GLFW_MOD_CONTROL) != 0) {
            app.commands.enqueue(WindowCommand::withDelta(
                    WindowCommandKind::CycleTab, ((mods & GLFW_MOD_SHIFT) != 0) ? -1 : 1));
            return;
        }
        if (key == GLFW_KEY_LEFT && (mods & GLFW_MOD_ALT) != 0) {
            app.commands.enqueue(WindowCommandKind::NavBack);
            return;
        }
        if (key == GLFW_KEY_RIGHT && (mods & GLFW_MOD_ALT) != 0) {
            app.commands.enqueue(WindowCommandKind::NavForward);
            return;
        }
        if (key == GLFW_KEY_F5 && noMods) {
            app.commands.enqueue(WindowCommandKind::RefreshFolder);
            return;
        }
        if (key == GLFW_KEY_ESCAPE) {
            if (app.modals.openDropdown() != ExplorerDropdownKind::None) {
                app.modals.closeDropdown();
            } else if (app.thumbSelection.size() > 1) {
                app.thumbGrid.selectIndex(app.thumbSelected, false);
            } else if (app.explorerState.hasActiveFilter()) {
                app.filters.clearAll(true);
            } else if (app.tabDragging) {
                app.nav.cancelTabDrag();
            } else if (app.windowHost.isMetadataWindowOpen()) {
                app.closeMetadataWindow();
            } else if (app.slideshow.isActive()) {
                app.imageView.stopSlideshow(true);
            } else {
                app.closeRequested = true;
            }
            return;
        }
        if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
            app.commands.enqueue(WindowCommandKind::OpenSelectedThumb);
            return;
        }
    }

    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if (key == GLFW_KEY_EQUAL || key == GLFW_KEY_KP_ADD) {
            app.commands.enqueue(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, 24));
            return;
        }
        if (key == GLFW_KEY_MINUS || key == GLFW_KEY_KP_SUBTRACT) {
            app.commands.enqueue(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, -24));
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
    const std::optional<size_t> idx = app.thumbGrid.activeIndex();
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
    if (app.filters.favoritesOnly) label += "  [Favorites]";
    if (app.isSelectedThumbRendering()) label += "  [Rendering...]";
    label += "  (" + std::to_string(app.thumbLayout.cellSize) + "px)";
    return label;
}
