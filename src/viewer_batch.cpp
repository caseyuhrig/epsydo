#include "viewer_app.h"
#include "metadata.h"
#include "progress_task.h"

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

void ViewerApp::deleteCurrentImage() {
    if (transferInProgress) return;
    activeViewMode().onDeleteAction(*this);
}

bool ViewerApp::confirmAndRecyclePath(
        const std::filesystem::path& target,
        bool& outIsDir,
        std::string& outItemName) {
    if (transferInProgress || showingEmptyMessage || target.empty()) return false;

    std::error_code dirEc;
    outIsDir = std::filesystem::is_directory(target, dirEc) && !dirEc;
    outItemName = utf8FromPath(target.filename());

    const bool confirmed = showConfirmModal(
            ModalTone::Danger,
            outIsDir ? "Delete Folder?" : "Delete File?",
            "Are you sure you want to send \"" + outItemName + "\" to the Recycle Bin?",
            "Delete",
            "Cancel");
    if (!confirmed) return false;

    if (thumbnailMode && !outIsDir && thumbSelected < thumbFiles.size()) {
        selectFolderIndexByPath(thumbFiles[thumbSelected]);
    }

    std::string err;
    if (!platform::recycleFileToTrash(activeWindow(), target, err)) {
        log(err);
        showToast("Delete Failed", "Could not delete " + outItemName, ModalTone::Danger, 3000);
        return false;
    }

    if (!outIsDir) {
        favorites.remove(target);
        invalidateFavoritesCache();
    }
    if (!outIsDir && FolderIndex::isSupportedImageExtension(target)) {
        folderIndex.removeFile(target);
    } else {
        folderIndex.refresh(std::nullopt);
    }
    folderWatcher.clearPending();
    log("Deleted to Recycle Bin: " + utf8FromPath(target));
    return true;
}

void ViewerApp::renameCurrentFile() {
    if (transferInProgress || showingEmptyMessage) return;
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

    const std::filesystem::path resolvedNew = resolveFullPath(newPath);
    if (!isDir) {
        favorites.rename(target, resolvedNew);
        invalidateFavoritesCache();
        for (auto& p : similarGroupedPaths) {
            if (pathsEqual(p, target)) p = resolvedNew;
        }
        for (auto& p : similarLowerResPaths) {
            if (pathsEqual(p, target)) p = resolvedNew;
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

                    movedCount++;
                    favorites.remove(ev.src);
                    invalidateFavoritesCache();

                    const bool actuallyRelocated = !pathsEqual(ev.src, ev.finalDest);
                    if (actuallyRelocated) {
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

    const std::vector<std::filesystem::path> files = folderIndex.allFiles();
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

    // Stage 3: Send duplicates to Recycle Bin in a single batched OS operation on a background thread.
    if (thumbnailMode && !isThumbDirectory(thumbSelected) && thumbSelected < thumbFiles.size()) {
        selectFolderIndexByPath(thumbFiles[thumbSelected]);
    }

    struct RecycledEvent {
        std::filesystem::path path;
        std::filesystem::path keptPath;
        bool ok = false;
        std::string error;
    };

    std::vector<std::filesystem::path> dupPaths;
    dupPaths.reserve(duplicates.size());
    for (const DuplicateItem& item : duplicates) {
        dupPaths.push_back(item.path);
    }

    std::mutex delMutex;
    std::vector<RecycledEvent> delEvents;
    std::string delFilename;
    std::atomic<size_t> delStarted{0};

    size_t delProcessed = 0;
    int deletedCount = 0;
    int failedCount = 0;
    size_t lastDelDisp = 0;
    bool pendingThumbRender = false;
    auto lastThumbRenderTime = std::chrono::steady_clock::now();
    std::filesystem::path replacementForCurrent;

    transferInProgress = true;
    resetCursorIdle(true);
    const ProgressTaskResult delRes = runProgressTask(
            windowHost,
            toPlatformRect(mon),
            "Deleting Duplicates",
            "Preparing...",
            duplicates.size(),
            [&](const std::atomic<bool>& cancelRequested) {
                platform::BatchRecycleCallbacks cb;
                cb.cancelRequested = &cancelRequested;
                cb.onItemStarting = [&](const size_t, const std::filesystem::path& path) {
                    {
                        const std::lock_guard<std::mutex> lock(delMutex);
                        delFilename = utf8FromPath(path.filename());
                    }
                    delStarted.fetch_add(1, std::memory_order_relaxed);
                };
                cb.onItemFinished = [&](const size_t idx, const std::filesystem::path& path,
                                        const bool ok, const std::string& err) {
                    const std::lock_guard<std::mutex> lock(delMutex);
                    delEvents.push_back({path, duplicates[idx].keptPath, ok, err});
                };
                platform::recycleFilesToTrash(nullptr, dupPaths, cb);
            },
            [&](const bool, const bool canceling) -> ProgressTickUpdate {
                std::vector<RecycledEvent> batch;
                std::string nameCopy;
                {
                    const std::lock_guard<std::mutex> lock(delMutex);
                    batch.swap(delEvents);
                    nameCopy = delFilename;
                }

                std::vector<std::filesystem::path> succeededPaths;
                succeededPaths.reserve(batch.size());
                for (const RecycledEvent& ev : batch) {
                    delProcessed++;
                    if (!ev.ok) {
                        failedCount++;
                        log(ev.error);
                        continue;
                    }
                    deletedCount++;
                    succeededPaths.push_back(ev.path);
                    if (!thumbnailMode && !currentFilePath.empty() && pathsEqual(ev.path, currentFilePath)) {
                        replacementForCurrent = ev.keptPath;
                    }
                }

                if (!succeededPaths.empty()) {
                    favorites.removeBatch(succeededPaths);
                    invalidateFavoritesCache();
                    if (folderIndex.removeFiles(succeededPaths) > 0 && thumbnailMode) {
                        pendingThumbRender = true;
                    }
                }

                if (pendingThumbRender && thumbnailMode) {
                    const auto now = std::chrono::steady_clock::now();
                    if (now - lastThumbRenderTime >= std::chrono::milliseconds(100)) {
                        lastThumbRenderTime = now;
                        pendingThumbRender = false;
                        syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
                        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
                        thumbQueueDirty = true;
                        thumbGridDirty = true;
                        starDirty = true;
                        renderSlot(active());
                    }
                }

                ProgressTickUpdate upd;
                const size_t started = delStarted.load(std::memory_order_relaxed);
                if (!canceling && started != lastDelDisp && started > 0) {
                    lastDelDisp = started;
                    const size_t dispNum = std::min(started, duplicates.size());
                    upd.statusText = "Deleting " + std::to_string(dispNum) + " of "
                            + std::to_string(duplicates.size()) + ": " + nameCopy;
                }
                upd.barPos = static_cast<int>(delProcessed * 1000u);
                return upd;
            });

    const bool delCancelled = delRes.cancelled;
    transferInProgress = false;
    folderWatcher.clearPending();
    resetCursorIdle(true);

    if (!thumbnailMode) {
        if (!replacementForCurrent.empty()) {
            const std::vector<std::filesystem::path> rem = folderIndex.allFiles();
            bool loaded = false;
            for (size_t i = 0; i < rem.size(); i++) {
                if (pathsEqual(rem[i], replacementForCurrent)) {
                    if (auto chosen = folderIndex.selectIndex(i);
                        chosen.has_value() && loadImage(*chosen, !fullscreen, false)) {
                        loaded = true;
                        break;
                    }
                }
            }
            if (!loaded && !rem.empty()) {
                if (auto chosen = folderIndex.selectIndex(folderIndex.currentIndex());
                    chosen.has_value()) {
                    loadImage(*chosen, !fullscreen, false);
                }
            }
        } else {
            prefetcher.requestNeighbors();
            starDirty = true;
            needsRender = true;
        }
    } else {
        syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        needsRender = true;
    }

    windowHost.focusSlot(activeSlot);

    if (deletedCount > 0) {
        const std::string msg = std::to_string(deletedCount) +
                (deletedCount == 1 ? " duplicate moved to Recycle Bin" : " duplicates moved to Recycle Bin") +
                (failedCount > 0 ? (" (" + std::to_string(failedCount) + " failed)") : "");
        showToast("Duplicates Removed", msg,
                failedCount > 0 ? ModalTone::Warning : ModalTone::Positive, 2800);
    } else if (failedCount > 0) {
        showToast("Delete Failed", "Could not remove " + std::to_string(failedCount) + " duplicate(s).",
                ModalTone::Danger, 3000);
    }

    log("Check for Duplicates: recycled " + std::to_string(deletedCount) + " duplicate(s)"
            + (delCancelled ? " (canceled)" : "")
            + (failedCount > 0 ? (" (" + std::to_string(failedCount) + " failed)") : ""));
}

void ViewerApp::checkForSimilarImages() {
    if (transferInProgress || showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = folderIndex.allFiles();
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

    struct VisualMeta {
        std::filesystem::path path;
        PerceptualHash hash;
        int origW = 0;
        int origH = 0;
        float aspect = 1.0f;
        uint64_t fileSize = 0;
        uint64_t lastWriteTime = UINT64_MAX;
    };

    std::vector<VisualMeta> metas(files.size());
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

                                VisualMeta vm;
                                vm.path = p;
                                const platform::FileTimes ft = platform::queryFileTimes(p);
                                if (ft.valid) {
                                    vm.fileSize = ft.sizeBytes;
                                    vm.lastWriteTime = ft.lastWriteTicks;
                                }
                                int pw = 0, ph = 0, pch = 0;
                                if (probeImageDimensions(p, pw, ph, pch) && pw > 0 && ph > 0) {
                                    vm.origW = pw;
                                    vm.origH = ph;
                                    vm.aspect = static_cast<float>(pw) / static_cast<float>(ph);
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
                                    if (img.pixels != nullptr && vm.origW == 0 && img.width > 0 && img.height > 0) {
                                        vm.origW = img.width;
                                        vm.origH = img.height;
                                        vm.aspect = static_cast<float>(img.width) / static_cast<float>(img.height);
                                    }
                                }
                                if (img.pixels != nullptr && img.width >= 4 && img.height >= 4) {
                                    vm.hash = computePerceptualDHash(img.pixels, img.width, img.height);
                                    if (vm.origW == 0) {
                                        vm.origW = img.width;
                                        vm.origH = img.height;
                                        vm.aspect = static_cast<float>(img.width) / static_cast<float>(img.height);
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

    // Union-Find clustering across 128-bit dual perceptual dHash (distance <= 14 & compatible aspect ratio).
    const size_t n = metas.size();
    std::vector<size_t> parent(n);
    for (size_t i = 0; i < n; i++) parent[i] = i;
    auto findRoot = [&](size_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    auto unite = [&](size_t a, size_t b) {
        a = findRoot(a);
        b = findRoot(b);
        if (a != b) parent[b] = a;
    };

    constexpr int MAX_DHASH_DIST = 14;  // Out of 128 bits (~89%+ structural similarity)
    for (size_t i = 0; i < n; i++) {
        if (!metas[i].hash.valid) continue;
        for (size_t j = i + 1; j < n; j++) {
            if (!metas[j].hash.valid) continue;
            const float arRatio = std::max(metas[i].aspect, metas[j].aspect) /
                                  std::max(0.01f, std::min(metas[i].aspect, metas[j].aspect));
            if (arRatio > 1.25f) continue;
            if (perceptualHashDistance(metas[i].hash, metas[j].hash) <= MAX_DHASH_DIST) {
                unite(i, j);
            }
        }
    }

    std::unordered_map<size_t, std::vector<size_t>> clusters;
    for (size_t i = 0; i < n; i++) {
        if (!metas[i].hash.valid) continue;
        clusters[findRoot(i)].push_back(i);
    }

    std::vector<std::filesystem::path> grouped;
    std::vector<std::filesystem::path> lowerRes;
    size_t groupCount = 0;
    uint64_t lowerBytes = 0;

    for (auto& [root, members] : clusters) {
        if (members.size() < 2) continue;
        groupCount++;
        // Rank best copy first: highest pixel count, then largest file size, then oldest timestamp.
        std::sort(members.begin(), members.end(), [&](const size_t a, const size_t b) {
            const uint64_t pxA = static_cast<uint64_t>(std::max(0, metas[a].origW)) *
                                 static_cast<uint64_t>(std::max(0, metas[a].origH));
            const uint64_t pxB = static_cast<uint64_t>(std::max(0, metas[b].origW)) *
                                 static_cast<uint64_t>(std::max(0, metas[b].origH));
            if (pxA != pxB) return pxA > pxB;
            if (metas[a].fileSize != metas[b].fileSize) return metas[a].fileSize > metas[b].fileSize;
            return metas[a].lastWriteTime < metas[b].lastWriteTime;
        });
        for (size_t k = 0; k < members.size(); k++) {
            const VisualMeta& vm = metas[members[k]];
            grouped.push_back(vm.path);
            if (k > 0) {
                lowerRes.push_back(vm.path);
                lowerBytes += vm.fileSize;
            }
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
    similarLowerResPaths = std::move(lowerRes);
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
    if (!similarReviewActive || similarLowerResPaths.empty() || transferInProgress) return;

    std::vector<std::filesystem::path> targets;
    uint64_t totalBytes = 0;
    std::error_code ec;
    for (const auto& p : similarLowerResPaths) {
        if (std::filesystem::exists(p, ec) && !ec) {
            targets.push_back(p);
            const auto ft = platform::queryFileTimes(p);
            if (ft.valid) totalBytes += ft.sizeBytes;
        }
        ec.clear();
    }
    if (targets.empty()) {
        showConfirmModal(ModalTone::Info, "Similar Cleanup",
                "All lower-resolution copies have already been removed.", "OK", "");
        return;
    }

    const std::string prompt =
            "Send " + std::to_string(targets.size()) +
            (targets.size() == 1 ? " lower-resolution copy (" : " lower-resolution copies (") +
            formatBytes(totalBytes) + ") to the Recycle Bin? The highest-resolution copy in each group will be kept.";
    if (!showConfirmModal(ModalTone::Danger, "Recycle Lower-Res Copies?", prompt, "Recycle", "Cancel")) {
        return;
    }

    std::mutex delMutex;
    std::vector<std::filesystem::path> succeeded;
    int failedCount = 0;
    std::atomic<size_t> delStarted{0};
    std::string delName;
    size_t lastDisp = 0;

    transferInProgress = true;
    resetCursorIdle(true);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    (void)runProgressTask(
            windowHost,
            toPlatformRect(mon),
            "Recycling Lower-Res Copies",
            "Preparing...",
            targets.size(),
            [&](const std::atomic<bool>& cancelRequested) {
                platform::BatchRecycleCallbacks cb;
                cb.cancelRequested = &cancelRequested;
                cb.onItemStarting = [&](const size_t, const std::filesystem::path& path) {
                    {
                        const std::lock_guard<std::mutex> lock(delMutex);
                        delName = utf8FromPath(path.filename());
                    }
                    delStarted.fetch_add(1, std::memory_order_relaxed);
                };
                cb.onItemFinished = [&](const size_t, const std::filesystem::path& path, const bool ok, const std::string&) {
                    const std::lock_guard<std::mutex> lock(delMutex);
                    if (ok) succeeded.push_back(path);
                    else failedCount++;
                };
                platform::recycleFilesToTrash(nullptr, targets, cb);
            },
            [&](const bool, const bool canceling) -> ProgressTickUpdate {
                ProgressTickUpdate upd;
                const size_t started = delStarted.load(std::memory_order_relaxed);
                if (!canceling && started != lastDisp && started > 0) {
                    lastDisp = started;
                    std::string name;
                    {
                        const std::lock_guard<std::mutex> lock(delMutex);
                        name = delName;
                    }
                    const size_t shown = std::min(started, targets.size());
                    upd.statusText = "Recycling " + std::to_string(shown) + " of " +
                            std::to_string(targets.size()) + ": " + name;
                    upd.barPos = static_cast<int>(shown * 1000u);
                }
                return upd;
            });

    transferInProgress = false;
    folderWatcher.clearPending();
    resetCursorIdle(true);

    if (!succeeded.empty()) {
        favorites.removeBatch(succeeded);
        invalidateFavoritesCache();
        folderIndex.removeFiles(succeeded);
    }
    clearAllFilters(true);
    windowHost.focusSlot(activeSlot);

    if (!succeeded.empty()) {
        showToast("Lower-Res Copies Recycled",
                std::to_string(succeeded.size()) +
                (succeeded.size() == 1 ? " image moved to Recycle Bin" : " images moved to Recycle Bin"),
                failedCount > 0 ? ModalTone::Warning : ModalTone::Positive, 2800);
    } else if (failedCount > 0) {
        showToast("Recycle Failed", "Could not recycle " + std::to_string(failedCount) + " image(s).",
                ModalTone::Danger, 3000);
    }
}
