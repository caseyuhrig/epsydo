#include "viewer_app.h"
#include "delete_plan.h"
#include "file_utils.h"
#include "metadata.h"
#include "progress_task.h"
#include "similar_images.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// Images to compare when looking for copies. Links are left out: a link always matches the file it points
// to, and "keeping" the link while recycling the real file would lose the image.
std::vector<std::filesystem::path> withoutLinks(std::vector<std::filesystem::path> files) {
    std::erase_if(files, [](const std::filesystem::path& p) { return file_utils::isLinkPath(p); });
    return files;
}

// Quick deletes finish before this, so they don't flash a progress window.
constexpr int DELETE_PROGRESS_DELAY_MS = 400;

}  // namespace

void ViewerApp::deleteCurrentImage() {
    if (transferInProgress) return;
    activeViewMode().onDeleteAction(*this);
}

DeleteResult ViewerApp::confirmAndDelete(const std::vector<std::filesystem::path>& items) {
    if (transferInProgress || showingEmptyMessage || items.empty()) return {};

    const DeletePlan plan = planDelete(items);
    const DeletePrompt prompt = describeDelete(plan);
    ModalDialogConfig cfg;
    cfg.tone = ModalTone::Danger;
    cfg.title = prompt.title;
    cfg.message = prompt.message;
    cfg.checkboxLabel = prompt.checkboxLabel;
    cfg.confirmLabel = "Delete";
    if (!runModalDialog(std::move(cfg))) return {};

    const bool includeSources = modalState.config.checkboxChecked;
    const DeleteResult result = deletePaths(
            pathsToDelete(plan, includeSources), "Deleting", DELETE_PROGRESS_DELAY_MS);
    const bool single = items.size() == 1 && !includeSources;
    showDeleteResult(result, "Deleted", single ? utf8FromPath(items[0].filename()) : "", "item", "items");
    return result;
}

DeleteResult ViewerApp::deletePaths(
        const std::vector<std::filesystem::path>& paths,
        const std::string& progressTitle,
        const int showProgressAfterMs) {
    DeleteResult result;
    if (transferInProgress || paths.empty()) return result;

    // After the delete, focus lands where the first deleted item was, like in Windows Explorer.
    size_t focusAfter = thumbSelected;
    if (thumbnailMode) {
        std::unordered_set<std::filesystem::path::string_type> doomed;
        for (const std::filesystem::path& p : paths) doomed.insert(p.native());
        const auto first = std::find_if(thumbFiles.begin(), thumbFiles.end(),
                [&](const std::filesystem::path& p) { return doomed.count(p.native()) > 0; });
        if (first != thumbFiles.end()) focusAfter = static_cast<size_t>(first - thumbFiles.begin());
    }
    const auto refreshGrid = [&]() {
        const std::filesystem::path focus = focusedThumbPath();
        syncThumbFilesFromFolderIndex(
                focus.empty() ? std::nullopt : std::optional<std::filesystem::path>(focus), focusAfter);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        uiDirty = true;
        needsRender = true;
    };

    struct FinishedItem {
        std::filesystem::path path;
        platform::DeleteOutcome outcome = platform::DeleteOutcome::Failed;
        std::string error;
    };

    // Deletes one batch on a background thread. Returns the items that can't go to the Recycle Bin.
    const auto run = [&](const std::vector<std::filesystem::path>& batch, const platform::DeleteMode mode) {
        std::vector<std::filesystem::path> noRecycleBin;
        std::mutex mutex;
        std::vector<FinishedItem> finished;
        std::string startedName;
        size_t started = 0;
        size_t shownStarted = 0;
        size_t processed = 0;
        bool gridStale = false;
        auto lastGridRefresh = std::chrono::steady_clock::now();
        GLFWwindow* const owner = activeWindow();

        transferInProgress = true;
        resetCursorIdle(true);
        const ProgressTaskResult task = runProgressTask(
                windowHost,
                toPlatformRect(monitorForWindow(owner)),
                progressTitle,
                "Preparing...",
                batch.size(),
                [&](const std::atomic<bool>& cancelRequested) {
                    platform::DeleteCallbacks cb;
                    cb.cancelRequested = &cancelRequested;
                    cb.onItemStarting = [&](const size_t, const std::filesystem::path& path) {
                        const std::lock_guard<std::mutex> lock(mutex);
                        startedName = utf8FromPath(path.filename());
                        started++;
                    };
                    cb.onItemFinished = [&](const size_t, const std::filesystem::path& path,
                                            const platform::DeleteOutcome outcome, const std::string& error) {
                        const std::lock_guard<std::mutex> lock(mutex);
                        finished.push_back({path, outcome, error});
                    };
                    platform::deleteFiles(owner, batch, mode, cb);
                },
                [&](const bool, const bool canceling) -> ProgressTickUpdate {
                    std::vector<FinishedItem> done;
                    ProgressTickUpdate upd;
                    {
                        const std::lock_guard<std::mutex> lock(mutex);
                        done.swap(finished);
                        if (!canceling && started != shownStarted) {
                            shownStarted = started;
                            upd.statusText = "Deleting " + std::to_string(std::min(started, batch.size())) + " of " +
                                    std::to_string(batch.size()) + ": " + startedName;
                        }
                    }

                    std::vector<std::filesystem::path> gone;
                    for (FinishedItem& item : done) {
                        processed++;
                        if (item.outcome == platform::DeleteOutcome::Deleted) {
                            gone.push_back(std::move(item.path));
                            continue;
                        }
                        log(item.error);
                        if (item.outcome == platform::DeleteOutcome::NoRecycleBin) {
                            noRecycleBin.push_back(std::move(item.path));
                        } else {
                            result.failed++;
                        }
                    }
                    if (!gone.empty()) {
                        favorites.removeBatch(gone);
                        invalidateFavoritesCache();
                        gridStale = folderIndex.removeFiles(gone) > 0 || gridStale;
                        (mode == platform::DeleteMode::Permanent ? result.permanent : result.recycled) += gone.size();
                        result.deleted.insert(result.deleted.end(), gone.begin(), gone.end());
                    }

                    const auto now = std::chrono::steady_clock::now();
                    if (gridStale && thumbnailMode && now - lastGridRefresh >= std::chrono::milliseconds(100)) {
                        lastGridRefresh = now;
                        gridStale = false;
                        refreshGrid();
                        renderSlot(active());
                    }
                    upd.barPos = static_cast<int>(processed * 1000u);
                    return upd;
                },
                showProgressAfterMs);
        transferInProgress = false;
        resetCursorIdle(true);
        result.cancelled = task.cancelled;
        return noRecycleBin;
    };

    const std::vector<std::filesystem::path> noRecycleBin = run(paths, platform::DeleteMode::RecycleBin);
    if (!noRecycleBin.empty() && !result.cancelled) {
        const std::string what = (noRecycleBin.size() == 1)
                ? "\"" + utf8FromPath(noRecycleBin[0].filename()) + "\""
                : countText(noRecycleBin.size(), "item", "items");
        if (showConfirmModal(ModalTone::Danger, "Delete Permanently?",
                    what + " can't go to the Recycle Bin. Delete permanently instead? This can't be undone.",
                    "Delete Permanently", "Cancel")) {
            run(noRecycleBin, platform::DeleteMode::Permanent);
        } else {
            result.keptNoRecycleBin = noRecycleBin.size();
        }
    }

    folderWatcher.clearPending();
    if (thumbnailMode) refreshGrid();
    windowHost.focusSlot(activeSlot);
    log("Deleted " + std::to_string(result.recycled) + " to the Recycle Bin and " + std::to_string(result.permanent) +
            " permanently (" + std::to_string(result.failed) + " failed, " +
            std::to_string(result.keptNoRecycleBin) + " kept)" + (result.cancelled ? " [canceled]" : ""));
    return result;
}

void ViewerApp::showDeleteResult(
        const DeleteResult& result,
        const std::string& title,
        const std::string& singleName,
        const std::string& singular,
        const std::string& plural) {
    const auto amount = [&](const size_t n) { return singleName.empty() ? countText(n, singular, plural) : singleName; };
    if (result.deleted.empty()) {
        if (result.failed > 0) {
            showToast("Delete Failed", "Could not delete " + amount(result.failed), ModalTone::Danger, 3000);
        } else if (result.keptNoRecycleBin > 0) {
            showToast("Not Deleted", "Nothing was deleted.", ModalTone::Info, 2500);
        }
        return;
    }
    std::string text;
    if (result.recycled > 0) text = amount(result.recycled) + " moved to Recycle Bin";
    if (result.permanent > 0) {
        text += (text.empty() ? amount(result.permanent) : ", " + std::to_string(result.permanent)) + " deleted permanently";
    }
    const size_t left = result.failed + result.keptNoRecycleBin;
    if (left > 0) text += " (" + std::to_string(left) + " not deleted)";
    showToast(title, text, (left > 0) ? ModalTone::Warning : ModalTone::Danger, 2800);
}

void ViewerApp::renameCurrentFile() {
    if (transferInProgress || showingEmptyMessage) return;
    if (thumbnailMode && thumbSelection.size() > 1) {
        showToast("Rename", "Select just one item to rename it.", ModalTone::Info, 2500);
        return;
    }
    const std::filesystem::path target = activeContextPath();
    if (target.empty()) return;

    std::error_code dirEc;
    const bool isDir = std::filesystem::is_directory(target, dirEc) && !dirEc;
    const std::string oldName = utf8FromPath(target.filename());

    auto trimName = [](std::string s) {
        while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
        return s;
    };

    const std::optional<std::string> newNameOpt = showInputModal(
            ModalTone::Positive,
            isDir ? "Rename Folder" : "Rename File",
            isDir ? "Enter a new name for this folder:" : "Enter a new filename:",
            oldName,
            /*selectStemOnly=*/!isDir,
            "Rename",
            [&](const std::string& raw) -> std::string {
                const std::string trimmed = trimName(raw);
                if (trimmed.empty()) return "Name cannot be empty.";
                if (trimmed.find('/') != std::string::npos || trimmed.find('\\') != std::string::npos ||
                    trimmed.find(':') != std::string::npos || trimmed.find('*') != std::string::npos ||
                    trimmed.find('?') != std::string::npos || trimmed.find('"') != std::string::npos ||
                    trimmed.find('<') != std::string::npos || trimmed.find('>') != std::string::npos ||
                    trimmed.find('|') != std::string::npos) {
                    return "Name contains invalid characters.";
                }
                const std::filesystem::path candidate = target.parent_path() / pathFromUtf8(trimmed);
                std::error_code ec;
                if (std::filesystem::exists(candidate, ec) && !ec && !pathsEqual(target, candidate)) {
                    return "An item with that name already exists.";
                }
                return {};
            });
    if (!newNameOpt.has_value()) return;

    const std::string newName = trimName(*newNameOpt);
    if (newName.empty() || newName == oldName) return;

    const std::filesystem::path newPath = target.parent_path() / pathFromUtf8(newName);
    std::error_code ec;
    std::filesystem::rename(target, newPath, ec);
    if (ec) {
        showConfirmModal(ModalTone::Danger, "Rename Failed",
                "Could not rename \"" + oldName + "\": " + ec.message(), "OK", "");
        return;
    }

    const std::filesystem::path resolvedNew = resolveFullPathKeepLink(newPath);
    if (!isDir) {
        favorites.rename(target, resolvedNew);
        invalidateFavoritesCache();
        for (auto& p : similarGroupedPaths) {
            if (pathsEqual(p, target)) p = resolvedNew;
        }
        for (auto& item : similarLowerRes) {
            if (pathsEqual(item.path, target)) item.path = resolvedNew;
            if (pathsEqual(item.keptPath, target)) item.keptPath = resolvedNew;
        }
    }
    if (!isDir && FolderIndex::isSupportedImageExtension(target) && FolderIndex::isSupportedImageExtension(resolvedNew)) {
        folderIndex.renameFile(target, resolvedNew);
    } else {
        folderIndex.refresh(resolvedNew);
    }
    folderWatcher.clearPending();
    if (!thumbnailMode && pathsEqual(currentFilePath, target)) {
        currentFilePath = resolvedNew;
        updateWindowTitle(currentFilePath);
        prefetcher.requestNeighbors();
    } else if (thumbnailMode) {
        syncThumbFilesFromFolderIndex(resolvedNew, thumbSelected);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        uiDirty = true;
        needsRender = true;
    }
    showToast("Renamed", newName, ModalTone::Positive);
    log("Renamed " + oldName + " -> " + newName);
}

void ViewerApp::buildMetadataTitleAndText(std::string& outTitle, std::string& outText) const {
    const std::filesystem::path targetPath = activeContextFilePath();
    const int knownW = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageWidth : 0;
    const int knownH = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageHeight : 0;
    outText = formatImageMetadataReport(targetPath, knownW, knownH);
    outTitle = "Image Info";
    if (!targetPath.empty()) {
        const std::string fname = utf8FromPath(resolveFullPath(targetPath).filename());
        if (!fname.empty()) outTitle = fname + " - Metadata";
    }
}

void ViewerApp::refreshMetadataWindow() {
    if (!windowHost.isMetadataWindowOpen()) return;
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    windowHost.updateMetadataWindow(title, text);
}

void ViewerApp::openMetadataWindow() {
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    windowHost.openMetadataWindow(toPlatformRect(mon), title, text);
}

void ViewerApp::closeMetadataWindow() {
    windowHost.closeMetadataWindow(activeSlot);
}

void ViewerApp::toggleMetadataWindow() {
    if (windowHost.isMetadataWindowOpen()) {
        closeMetadataWindow();
        log("Metadata window: closed");
    } else {
        openMetadataWindow();
        log("Metadata window: opened");
    }
}

void ViewerApp::moveFavorites() {
    if (transferInProgress) return;
    reloadFavoritesIfChanged();
    const std::vector<std::filesystem::path> list = favoritesInCurrentFolder();
    if (list.empty()) {
        log("Move Favorites: no favorites in current folder");
        return;
    }

    windowHost.setContextMenuOpen(true);
    resetCursorIdle(true);
    const std::optional<std::filesystem::path> destOpt =
            platform::pickFolderDialog(activeWindow(), "Move Favorites", "Move");
    windowHost.setContextMenuOpen(false);
    resetCursorIdle(true);
    if (!destOpt.has_value() || destOpt->empty()) return;

    const std::filesystem::path destDir = resolveFullPath(stripTrailingSeparators(*destOpt));
    const std::filesystem::path activeDir = activeFolderPath();
    const bool destIsCurrentDir = !activeDir.empty() && pathsEqual(activeDir, destDir);
    if (destIsCurrentDir) {
        showToast("Already in Folder", "Favorites are already in that folder.", ModalTone::Info, 2400);
        return;
    }

    if (thumbnailMode && !isThumbDirectory(thumbSelected) && thumbSelected < thumbFiles.size()) {
        selectFolderIndexByPath(thumbFiles[thumbSelected]);
    }

    std::unordered_set<std::string> pendingKeys;
    pendingKeys.reserve(list.size());
    for (const std::filesystem::path& item : list) {
        pendingKeys.insert(FavoritesStore::normalizeKey(item));
    }

    struct CompletedMoveEvent {
        std::filesystem::path src;
        std::filesystem::path finalDest;
        platform::MoveFileOutcome outcome = platform::MoveFileOutcome::Failed;
        std::string error;
    };

    std::mutex eventMutex;
    std::vector<CompletedMoveEvent> completedEvents;
    std::string activeFilename;
    size_t activeFileIndex = static_cast<size_t>(-1);
    std::atomic<int> currentFileSubProgress{0};

    bool currentImageMoved = false;
    bool anyMovedIntoCurrentDir = false;
    size_t processedCount = 0;
    int movedCount = 0;
    int failedCount = 0;
    bool cancelled = false;
    size_t lastDisplayedIndex = static_cast<size_t>(-1);

    transferInProgress = true;
    resetCursorIdle(true);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    const ProgressTaskResult taskRes = runProgressTask(
            windowHost,
            toPlatformRect(mon),
            "Moving Favorites",
            "Preparing...",
            list.size(),
            [&](const std::atomic<bool>& cancelRequested) {
                platform::MoveProgressCallbacks progressCtx{&cancelRequested, &currentFileSubProgress};
                for (size_t i = 0; i < list.size(); i++) {
                    if (cancelRequested.load(std::memory_order_relaxed)) {
                        break;
                    }
                    const std::filesystem::path& src = list[i];
                    currentFileSubProgress.store(0, std::memory_order_relaxed);
                    {
                        const std::lock_guard<std::mutex> lock(eventMutex);
                        activeFileIndex = i;
                        activeFilename = utf8FromPath(src.filename());
                    }

                    std::filesystem::path finalDest;
                    std::string moveError;
                    const platform::MoveFileOutcome outcome = platform::moveFilePreservingTimestamps(
                            src, destDir, finalDest, moveError, &progressCtx);
                    {
                        const std::lock_guard<std::mutex> lock(eventMutex);
                        completedEvents.push_back({src, std::move(finalDest), outcome, std::move(moveError)});
                    }
                    if (outcome == platform::MoveFileOutcome::Cancelled) {
                        break;
                    }
                }
            },
            [&](const bool doneNow, const bool cancelingNow) -> ProgressTickUpdate {
                std::vector<CompletedMoveEvent> batch;
                std::string currentNameCopy;
                size_t dispIdx = static_cast<size_t>(-1);
                {
                    const std::lock_guard<std::mutex> lock(eventMutex);
                    batch.swap(completedEvents);
                    currentNameCopy = activeFilename;
                    dispIdx = activeFileIndex;
                }

                bool thumbNeedsUpdate = false;
                for (const CompletedMoveEvent& ev : batch) {
                    pendingKeys.erase(FavoritesStore::normalizeKey(ev.src));
                    if (ev.outcome == platform::MoveFileOutcome::Cancelled) {
                        cancelled = true;
                        continue;
                    }
                    processedCount++;
                    if (ev.outcome == platform::MoveFileOutcome::Missing) {
                        favorites.remove(ev.src);
                        invalidateFavoritesCache();
                        if (folderIndex.removeFile(ev.src) && thumbnailMode) {
                            thumbNeedsUpdate = true;
                        }
                        continue;
                    }
                    if (ev.outcome == platform::MoveFileOutcome::Failed) {
                        failedCount++;
                        log(ev.error);
                        continue;
                    }

                    const bool actuallyRelocated = !pathsEqual(ev.src, ev.finalDest);
                    if (actuallyRelocated) {
                        movedCount++;
                        favorites.remove(ev.src);
                        invalidateFavoritesCache();
                        const bool removedFromFolder = folderIndex.removeFile(ev.src);
                        if (destIsCurrentDir) {
                            anyMovedIntoCurrentDir = true;
                        }
                        if (!thumbnailMode && !currentFilePath.empty() && pathsEqual(ev.src, currentFilePath)) {
                            // Immediately jump to the next remaining non-favorite image so the viewer
                            // never lingers on a file that was already moved out.
                            if (loadNextNonPendingImage(pendingKeys)) {
                                windowHost.bringProgressDialogToFront();
                            } else {
                                currentImageMoved = true;
                            }
                        } else if (thumbnailMode && removedFromFolder) {
                            thumbNeedsUpdate = true;
                        }
                    } else if (thumbnailMode) {
                        starDirty = true;
                        thumbNeedsUpdate = true;
                    }
                }

                if (thumbNeedsUpdate && thumbnailMode) {
                    syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
                    if (thumbFiles.empty()) {
                        updateWindowTitle({});
                    }
                    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
                    thumbQueueDirty = true;
                    thumbGridDirty = true;
                    starDirty = true;
                    renderSlot(active());
                } else if (!thumbnailMode && needsRender) {
                    renderSlot(active());
                }

                ProgressTickUpdate upd;
                if (!cancelingNow && dispIdx != lastDisplayedIndex && dispIdx < list.size()) {
                    lastDisplayedIndex = dispIdx;
                    upd.statusText = "Moving " + std::to_string(dispIdx + 1) + " of "
                            + std::to_string(list.size()) + ": " + currentNameCopy;
                }
                const int sub = doneNow
                        ? 0
                        : std::clamp(currentFileSubProgress.load(std::memory_order_relaxed), 0, 1000);
                upd.barPos = std::min(
                        static_cast<int>(list.size() * 1000u),
                        static_cast<int>(processedCount * 1000u) + sub);
                return upd;
            });

    if (taskRes.cancelled) {
        cancelled = true;
    }
    transferInProgress = false;
    folderWatcher.clearPending();
    resetCursorIdle(true);

    if (anyMovedIntoCurrentDir) {
        const std::optional<std::filesystem::path> focus = thumbnailMode
                ? (thumbSelected < thumbFiles.size() ? std::optional<std::filesystem::path>(thumbFiles[thumbSelected]) : std::nullopt)
                : (currentFilePath.empty() ? std::nullopt : std::optional<std::filesystem::path>(currentFilePath));
        folderIndex.refresh(focus);
    }

    const size_t remainingCount = folderIndex.imageCount();
    if (thumbnailMode) {
        syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        uiDirty = true;
        needsRender = true;
    } else if (remainingCount == 0) {
        showEmptyFolderMessage();
    } else {
        if (currentImageMoved) {
            bool loadedNext = false;
            size_t idx = folderIndex.currentIndex();
            for (size_t attempt = 0; attempt < remainingCount; attempt++) {
                const std::optional<std::filesystem::path> nextPath = folderIndex.selectIndex(idx % remainingCount);
                if (nextPath.has_value() && loadImage(*nextPath, !fullscreen, false)) {
                    loadedNext = true;
                    break;
                }
                idx++;
            }
            if (!loadedNext) {
                showEmptyFolderMessage();
            }
        } else {
            prefetcher.requestNeighbors();
            starDirty = true;
            needsRender = true;
        }
    }

    windowHost.focusSlot(activeSlot);

    log("Moved " + std::to_string(movedCount) + " favorite(s) to " + utf8FromPath(destDir)
            + (cancelled ? " (canceled)" : "")
            + (failedCount > 0 ? (" (" + std::to_string(failedCount) + " failed)") : ""));
}

void ViewerApp::checkForDuplicates() {
    if (transferInProgress || showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = withoutLinks(folderIndex.allFiles());
    log("Check for Duplicates started (images=" + std::to_string(files.size()) + ")");
    if (files.size() < 2) {
        showConfirmModal(ModalTone::Info, "Check for Duplicates",
                "No duplicate images were found in this folder.", "OK", "");
        return;
    }

    const std::string scanPrompt =
            "Scan " + std::to_string(files.size()) + " images in \"" +
            utf8FromPath(activeFolderPath().filename().empty() ? activeFolderPath() : activeFolderPath().filename()) +
            "\" for exact duplicates?";
    if (!showConfirmModal(ModalTone::Positive, "Scan for Duplicates?", scanPrompt, "Scan", "Cancel")) {
        return;
    }

    struct FileMeta {
        std::filesystem::path path;
        uint64_t size = 0;
        uint64_t lastWriteTime = UINT64_MAX;
        uint64_t creationTime = UINT64_MAX;
    };

    // Stage 1: Group by exact file size so uniquely sized files never need to be read.
    std::unordered_map<uint64_t, std::vector<FileMeta>> bySize;
    bySize.reserve(files.size());
    for (const std::filesystem::path& p : files) {
        const platform::FileTimes ft = platform::queryFileTimes(p);
        if (!ft.valid) continue;
        bySize[ft.sizeBytes].push_back({p, ft.sizeBytes, ft.lastWriteTicks, ft.creationTicks});
    }

    std::vector<FileMeta> candidates;
    for (auto& [sz, group] : bySize) {
        if (group.size() >= 2) {
            for (auto& item : group) {
                candidates.push_back(std::move(item));
            }
        }
    }

    if (candidates.empty()) {
        showConfirmModal(ModalTone::Info, "Check for Duplicates",
                "No duplicate images were found in this folder.", "OK", "");
        return;
    }

    // Stage 2: Compute SHA-256 checksums across CPU cores for all size-matched candidates.
    struct DuplicateItem {
        std::filesystem::path path;
        std::filesystem::path keptPath;
        uint64_t size = 0;
    };

    std::mutex scanMutex;
    std::string scanFilename;
    std::atomic<size_t> nextCandidate{0};
    std::atomic<size_t> scanCompleted{0};
    std::unordered_map<std::string, std::vector<FileMeta>> byHash;
    size_t lastScanDisp = static_cast<size_t>(-1);

    transferInProgress = true;
    resetCursorIdle(true);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    const ProgressTaskResult scanRes = runProgressTask(
            windowHost,
            toPlatformRect(mon),
            "Checking for Duplicates",
            "Preparing...",
            candidates.size(),
            [&](const std::atomic<bool>& cancelRequested) {
                const unsigned int hw = std::thread::hardware_concurrency();
                const size_t threadCount = std::min<size_t>(
                        candidates.size(),
                        static_cast<size_t>(std::clamp(hw == 0 ? 4u : hw, 2u, 8u)));

                std::vector<std::thread> scanWorkers;
                scanWorkers.reserve(threadCount);
                for (size_t t = 0; t < threadCount; t++) {
                    scanWorkers.emplace_back([&]() {
                        try {
                            for (;;) {
                                if (cancelRequested.load(std::memory_order_relaxed)) break;
                                const size_t i = nextCandidate.fetch_add(1, std::memory_order_relaxed);
                                if (i >= candidates.size()) break;
                                {
                                    const std::lock_guard<std::mutex> lock(scanMutex);
                                    scanFilename = utf8FromPath(candidates[i].path.filename());
                                }
                                if (auto digest = platform::computeFileSha256(candidates[i].path, &cancelRequested, nullptr)) {
                                    std::string key(reinterpret_cast<const char*>(digest->data()), digest->size());
                                    const std::lock_guard<std::mutex> lock(scanMutex);
                                    byHash[std::move(key)].push_back(candidates[i]);
                                }
                                scanCompleted.fetch_add(1, std::memory_order_relaxed);
                            }
                        } catch (const std::exception& e) {
                            logError(std::string("Duplicate scan worker exception: ") + e.what());
                        } catch (...) {
                            logError("Duplicate scan worker unknown exception");
                        }
                    });
                }
                for (std::thread& w : scanWorkers) {
                    if (w.joinable()) w.join();
                }
            },
            [&](const bool, const bool canceling) -> ProgressTickUpdate {
                ProgressTickUpdate upd;
                const size_t doneCount = scanCompleted.load(std::memory_order_relaxed);
                const size_t shownIdx = std::min(doneCount + 1, candidates.size());
                if (!canceling && doneCount != lastScanDisp) {
                    lastScanDisp = doneCount;
                    std::string name;
                    {
                        const std::lock_guard<std::mutex> lock(scanMutex);
                        name = scanFilename;
                    }
                    upd.statusText = "Checking " + std::to_string(shownIdx) + " of "
                            + std::to_string(candidates.size()) + (name.empty() ? "" : (": " + name));
                }
                upd.barPos = static_cast<int>(std::min(doneCount, candidates.size()) * 1000u);
                return upd;
            });

    transferInProgress = false;
    resetCursorIdle(true);

    if (scanRes.cancelled) {
        windowHost.focusSlot(activeSlot);
        return;
    }

    std::vector<DuplicateItem> duplicates;
    size_t duplicateGroups = 0;
    uint64_t totalDuplicateBytes = 0;

    for (auto& [hashKey, group] : byHash) {
        if (group.size() < 2) continue;
        duplicateGroups++;
        // Keep the oldest copy (smallest LastWriteTime; tiebreak by CreationTime, then shortest/earliest name).
        std::sort(group.begin(), group.end(), [](const FileMeta& a, const FileMeta& b) {
            if (a.lastWriteTime != b.lastWriteTime) return a.lastWriteTime < b.lastWriteTime;
            if (a.creationTime != b.creationTime) return a.creationTime < b.creationTime;
            const std::string nameA = utf8FromPath(a.path.filename());
            const std::string nameB = utf8FromPath(b.path.filename());
            if (nameA.size() != nameB.size()) return nameA.size() < nameB.size();
            return platform::caseInsensitiveCompare(nameA, nameB) < 0;
        });
        const std::filesystem::path& kept = group[0].path;
        for (size_t i = 1; i < group.size(); i++) {
            duplicates.push_back({group[i].path, kept, group[i].size});
            totalDuplicateBytes += group[i].size;
        }
    }

    if (duplicates.empty()) {
        showConfirmModal(ModalTone::Info, "Check for Duplicates",
                "No duplicate images were found in this folder.", "OK", "");
        return;
    }

    const std::string dupWord = (duplicates.size() == 1) ? "duplicate image" : "duplicate images";
    const std::string grpWord = (duplicateGroups == 1) ? "group" : "groups";
    const std::string prompt =
            "Found " + std::to_string(duplicates.size()) + " " + dupWord +
            " across " + std::to_string(duplicateGroups) + " " + grpWord +
            " (" + formatBytes(totalDuplicateBytes) + "). The oldest copy of each image will be kept.";

    if (!showConfirmModal(ModalTone::Danger, "Delete Duplicates?", prompt, "Delete Duplicates", "Cancel")) {
        return;
    }

    // Stage 3: Delete them.
    std::vector<std::filesystem::path> dupPaths;
    dupPaths.reserve(duplicates.size());
    for (const DuplicateItem& item : duplicates) {
        dupPaths.push_back(item.path);
    }
    const DeleteResult result = deletePaths(dupPaths, "Deleting Duplicates");

    // In Image View, move on to the kept copy if the image on screen was one of the duplicates.
    if (!thumbnailMode) {
        const auto wasDeleted = [&](const std::filesystem::path& p) {
            return std::any_of(result.deleted.begin(), result.deleted.end(),
                    [&](const std::filesystem::path& d) { return pathsEqual(d, p); });
        };
        const auto shown = std::find_if(duplicates.begin(), duplicates.end(),
                [&](const DuplicateItem& item) { return pathsEqual(item.path, currentFilePath); });
        if (shown != duplicates.end() && wasDeleted(shown->path)) {
            if (!selectFolderIndexByPath(shown->keptPath) || !loadImage(shown->keptPath, !fullscreen, false)) {
                if (const auto next = folderIndex.selectIndex(folderIndex.currentIndex()); next.has_value()) {
                    loadImage(*next, !fullscreen, false);
                }
            }
        } else {
            prefetcher.requestNeighbors();
            starDirty = true;
            needsRender = true;
        }
    }
    showDeleteResult(result, "Duplicates Removed", "", "duplicate", "duplicates");
}

void ViewerApp::checkForSimilarImages() {
    if (transferInProgress || showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = withoutLinks(folderIndex.allFiles());
    log("Find Visually Similar started (images=" + std::to_string(files.size()) + ")");
    if (files.size() < 2) {
        showConfirmModal(ModalTone::Info, "Find Visually Similar",
                "Need at least 2 images in this folder to compare.", "OK", "");
        return;
    }

    const std::string folderLabel = utf8FromPath(
            activeFolderPath().filename().empty() ? activeFolderPath() : activeFolderPath().filename());
    const std::string scanPrompt =
            "Analyze " + std::to_string(files.size()) + " images in \"" + folderLabel +
            "\" using perceptual hashing to find resized copies, format duplicates (PNG/JPG), and near-identical images?";
    if (!showConfirmModal(ModalTone::Custom, "Find Visually Similar?", scanPrompt, "Scan", "Cancel")) {
        return;
    }

    std::vector<SimilarCandidate> metas(files.size());
    std::mutex scanMutex;
    std::string scanFilename;
    std::atomic<size_t> nextIdx{0};
    std::atomic<size_t> completed{0};
    size_t lastDisp = static_cast<size_t>(-1);

    transferInProgress = true;
    resetCursorIdle(true);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    const ProgressTaskResult scanRes = runProgressTask(
            windowHost,
            toPlatformRect(mon),
            "Finding Visually Similar Images",
            "Preparing...",
            files.size(),
            [&](const std::atomic<bool>& cancelRequested) {
                const unsigned int hw = std::thread::hardware_concurrency();
                const size_t threadCount = std::min<size_t>(
                        files.size(),
                        static_cast<size_t>(std::clamp(hw == 0 ? 4u : hw, 2u, 8u)));

                std::vector<std::thread> workers;
                workers.reserve(threadCount);
                for (size_t t = 0; t < threadCount; t++) {
                    workers.emplace_back([&]() {
                        try {
                            for (;;) {
                                if (cancelRequested.load(std::memory_order_relaxed)) break;
                                const size_t i = nextIdx.fetch_add(1, std::memory_order_relaxed);
                                if (i >= files.size()) break;
                                const std::filesystem::path& p = files[i];
                                {
                                    const std::lock_guard<std::mutex> lock(scanMutex);
                                    scanFilename = utf8FromPath(p.filename());
                                }

                                SimilarCandidate vm;
                                const platform::FileTimes ft = platform::queryFileTimes(p);
                                if (ft.valid) {
                                    vm.fileSize = ft.sizeBytes;
                                    vm.lastWriteTime = ft.lastWriteTicks;
                                }
                                int pw = 0, ph = 0, pch = 0;
                                if (probeImageDimensions(p, pw, ph, pch) && pw > 0 && ph > 0) {
                                    vm.width = pw;
                                    vm.height = ph;
                                }

                                // Fast path: reuse cached thumbnail PNG from ~/.epsydo/thumbs/ when fresh!
                                LoadedImage img;
                                const std::filesystem::path thumbPath = ThumbCache::cachePathFor(p);
                                std::error_code ec1, ec2;
                                if (std::filesystem::is_regular_file(thumbPath, ec1) && !ec1) {
                                    const auto tTime = std::filesystem::last_write_time(thumbPath, ec1);
                                    const auto sTime = std::filesystem::last_write_time(p, ec2);
                                    if (!ec1 && !ec2 && tTime >= sTime) {
                                        img = decodeImageFile(thumbPath);
                                    }
                                }
                                if (img.pixels == nullptr) {
                                    img = decodeImageFile(p);
                                    if (img.pixels != nullptr && vm.width == 0 && img.width > 0 && img.height > 0) {
                                        vm.width = img.width;
                                        vm.height = img.height;
                                    }
                                }
                                if (img.pixels != nullptr && img.width >= 4 && img.height >= 4) {
                                    vm.hash = computePerceptualDHash(img.pixels, img.width, img.height);
                                    if (vm.width == 0) {
                                        vm.width = img.width;
                                        vm.height = img.height;
                                    }
                                }
                                metas[i] = std::move(vm);
                                completed.fetch_add(1, std::memory_order_relaxed);
                            }
                        } catch (const std::exception& e) {
                            logError(std::string("Similar scan worker exception: ") + e.what());
                        } catch (...) {
                            logError("Similar scan worker unknown exception");
                        }
                    });
                }
                for (std::thread& w : workers) {
                    if (w.joinable()) w.join();
                }
            },
            [&](const bool, const bool canceling) -> ProgressTickUpdate {
                ProgressTickUpdate upd;
                const size_t doneCount = completed.load(std::memory_order_relaxed);
                const size_t shownIdx = std::min(doneCount + 1, files.size());
                if (!canceling && doneCount != lastDisp) {
                    lastDisp = doneCount;
                    std::string name;
                    {
                        const std::lock_guard<std::mutex> lock(scanMutex);
                        name = scanFilename;
                    }
                    upd.statusText = "Analyzing " + std::to_string(shownIdx) + " of "
                            + std::to_string(files.size()) + (name.empty() ? "" : (": " + name));
                }
                upd.barPos = static_cast<int>(std::min(doneCount, files.size()) * 1000u);
                return upd;
            });

    transferInProgress = false;
    resetCursorIdle(true);

    if (scanRes.cancelled) {
        windowHost.focusSlot(activeSlot);
        return;
    }

    const std::vector<SimilarGroup> groups = groupSimilarImages(metas);
    const size_t groupCount = groups.size();
    std::vector<std::filesystem::path> grouped;
    std::vector<SimilarLowerRes> lowerRes;
    uint64_t lowerBytes = 0;
    for (const SimilarGroup& group : groups) {
        for (const size_t idx : group.members) {
            grouped.push_back(files[idx]);
        }
        for (const SimilarGroup::Redundant& item : group.redundant) {
            lowerRes.push_back({files[item.index], files[item.keptIndex]});
            lowerBytes += metas[item.index].fileSize;
        }
    }

    windowHost.focusSlot(activeSlot);

    if (groupCount == 0) {
        showConfirmModal(ModalTone::Info, "Find Visually Similar",
                "No visually similar images were found in this folder.", "OK", "");
        return;
    }

    const std::string grpWord = (groupCount == 1) ? "similar group" : "similar groups";
    const std::string prompt =
            "Found " + std::to_string(grouped.size()) + " images across " + std::to_string(groupCount) + " " + grpWord +
            " (" + std::to_string(lowerRes.size()) + " lower-res / redundant copies, " + formatBytes(lowerBytes) + "). "
            "Show them grouped side-by-side in the grid so you can inspect them or clean up from Tools?";

    if (!showConfirmModal(ModalTone::Custom, "Visually Similar Images Found", prompt, "Show Grouped", "Cancel")) {
        return;
    }

    similarReviewActive = true;
    similarGroupedPaths = std::move(grouped);
    similarLowerRes = std::move(lowerRes);
    similarGroupCount = groupCount;
    if (!thumbnailMode) {
        enterThumbnailMode();
    }
    applyActiveFiltersAndRefresh(true);
    showToast("Similar Review Active",
            std::to_string(similarGroupCount) + " groups shown · Use Tools to clean up or Esc to exit",
            ModalTone::Custom, 3200);
}

void ViewerApp::recycleSimilarLowerRes() {
    if (!similarReviewActive || similarLowerRes.empty() || transferInProgress) return;

    std::vector<std::filesystem::path> targets;
    uint64_t totalBytes = 0;
    size_t skippedNoKeptCopy = 0;
    for (const SimilarLowerRes& item : similarLowerRes) {
        const platform::FileTimes ft = platform::queryFileTimes(item.path);
        if (!ft.valid) continue;
        // The better copy may have been deleted or moved during the review. Then this one is worth keeping.
        if (!platform::queryFileTimes(item.keptPath).valid) {
            skippedNoKeptCopy++;
            continue;
        }
        targets.push_back(item.path);
        totalBytes += ft.sizeBytes;
    }
    if (targets.empty()) {
        showConfirmModal(ModalTone::Info, "Similar Cleanup",
                skippedNoKeptCopy > 0
                        ? "Nothing to clean up. The better copies are gone, so the remaining ones were kept."
                        : "All lower-resolution copies have already been removed.", "OK", "");
        return;
    }

    const std::string prompt =
            "Send " + std::to_string(targets.size()) +
            (targets.size() == 1 ? " lower-resolution copy (" : " lower-resolution copies (") +
            formatBytes(totalBytes) + ") to the Recycle Bin? The best copy of each will be kept.";
    if (!showConfirmModal(ModalTone::Danger, "Recycle Lower-Res Copies?", prompt, "Recycle", "Cancel")) {
        return;
    }

    const DeleteResult result = deletePaths(targets, "Recycling Lower-Res Copies");
    clearAllFilters(true);
    showDeleteResult(result, "Lower-Res Copies Removed", "", "image", "images");
}
