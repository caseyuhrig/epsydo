#include "explorer_window.h"
#include "compressed_file.h"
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
#include <memory>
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

void ExplorerWindow::deleteCurrentImage() {
    if (transferInProgress || modalActive) return;
    activeViewMode().onDeleteAction(*this);
}

void ExplorerWindow::confirmAndDelete(
        const std::vector<std::filesystem::path>& items,
        std::function<void(const DeleteResult&)> onComplete) {
    if (transferInProgress || modalActive || showingEmptyMessage || items.empty()) {
        if (onComplete) onComplete({});
        return;
    }

    auto plan = std::make_shared<DeletePlan>(planDelete(items));
    const DeletePrompt prompt = describeDelete(*plan);
    ModalDialogConfig cfg;
    cfg.tone = ModalTone::Danger;
    cfg.title = prompt.title;
    cfg.message = prompt.message;
    cfg.checkboxLabel = prompt.checkboxLabel;
    cfg.confirmLabel = "Delete";
    const size_t itemCount = items.size();
    const std::string singleName = (itemCount == 1) ? utf8FromPath(items[0].filename()) : std::string{};

    openModalDialog(std::move(cfg), nullptr,
            [this, plan, itemCount, singleName, cb = std::move(onComplete)](
                    const bool accepted, std::string, const bool checkboxChecked) mutable {
                if (!accepted) {
                    if (cb) cb({});
                    return;
                }
                const bool includeSources = checkboxChecked;
                const bool single = (itemCount == 1 && !includeSources);
                deletePaths(
                        pathsToDelete(*plan, includeSources),
                        "Deleting",
                        DELETE_PROGRESS_DELAY_MS,
                        [this, single, singleName, cb = std::move(cb)](const DeleteResult& result) {
                            showDeleteResult(result, "Deleted", single ? singleName : "", "item", "items");
                            if (cb) cb(result);
                        });
            });
}

void ExplorerWindow::deletePaths(
        const std::vector<std::filesystem::path>& paths,
        const std::string& progressTitle,
        const int showProgressAfterMs,
        std::function<void(const DeleteResult&)> onComplete) {
    if (transferInProgress || paths.empty()) {
        if (onComplete) onComplete({});
        return;
    }

    // After the delete, focus lands where the first deleted item was, like in Windows Explorer.
    size_t focusAfter = thumbSelected;
    if (thumbnailMode) {
        std::unordered_set<std::filesystem::path::string_type> doomed;
        for (const std::filesystem::path& p : paths) doomed.insert(p.native());
        const auto first = std::find_if(thumbFiles.begin(), thumbFiles.end(),
                [&](const std::filesystem::path& p) { return doomed.count(p.native()) > 0; });
        if (first != thumbFiles.end()) focusAfter = static_cast<size_t>(first - thumbFiles.begin());
    }

    struct FinishedItem {
        std::filesystem::path path;
        platform::DeleteOutcome outcome = platform::DeleteOutcome::Failed;
        std::string error;
    };

    struct DeleteOpState {
        DeleteResult result;
        std::string progressTitle;
        int showProgressAfterMs = 0;
        size_t focusAfter = 0;
        std::function<void(const DeleteResult&)> onComplete;
    };

    auto op = std::make_shared<DeleteOpState>();
    op->progressTitle = progressTitle;
    op->showProgressAfterMs = showProgressAfterMs;
    op->focusAfter = focusAfter;
    op->onComplete = std::move(onComplete);

    auto refreshGrid = [this, op]() {
        const std::filesystem::path focus = focusedThumbPath();
        syncThumbFilesFromFolderIndex(
                focus.empty() ? std::nullopt : std::optional<std::filesystem::path>(focus), op->focusAfter);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        uiDirty = true;
        needsRender = true;
    };

    auto finishAll = [this, op, refreshGrid]() {
        folderWatcher.clearPending();
        if (thumbnailMode) refreshGrid();
        windowHost.focusSlot(activeSlot);
        log("Deleted " + std::to_string(op->result.recycled) + " to the Recycle Bin and " +
                std::to_string(op->result.permanent) + " permanently (" +
                std::to_string(op->result.failed) + " failed, " +
                std::to_string(op->result.keptNoRecycleBin) + " kept)" +
                (op->result.cancelled ? " [canceled]" : ""));
        if (op->onComplete) {
            op->onComplete(op->result);
        }
    };

    auto runBatch = [this, op, refreshGrid](
                            std::vector<std::filesystem::path> batch,
                            const platform::DeleteMode mode,
                            std::function<void(std::vector<std::filesystem::path>)> onBatchDone) {
        struct BatchState {
            std::vector<std::filesystem::path> batch;
            std::vector<std::filesystem::path> noRecycleBin;
            std::mutex mutex;
            std::vector<FinishedItem> finished;
            std::string startedName;
            size_t started = 0;
            size_t shownStarted = 0;
            size_t processed = 0;
            bool gridStale = false;
            std::chrono::steady_clock::time_point lastGridRefresh = std::chrono::steady_clock::now();
            GLFWwindow* owner = nullptr;
        };

        auto bs = std::make_shared<BatchState>();
        bs->batch = std::move(batch);
        bs->owner = activeWindow();

        startProgressTask(
                ModalTone::Danger,
                op->progressTitle,
                "Preparing...",
                bs->batch.size(),
                [bs, mode](const std::atomic<bool>& cancelRequested) {
                    platform::DeleteCallbacks cb;
                    cb.cancelRequested = &cancelRequested;
                    cb.onItemStarting = [bs](const size_t, const std::filesystem::path& path) {
                        const std::lock_guard<std::mutex> lock(bs->mutex);
                        bs->startedName = utf8FromPath(path.filename());
                        bs->started++;
                    };
                    cb.onItemFinished = [bs](const size_t, const std::filesystem::path& path,
                                             const platform::DeleteOutcome outcome, const std::string& error) {
                        const std::lock_guard<std::mutex> lock(bs->mutex);
                        bs->finished.push_back({path, outcome, error});
                    };
                    platform::deleteFiles(bs->owner, bs->batch, mode, cb);
                },
                [this, op, bs, mode, refreshGrid](const bool, const bool canceling) -> ProgressTickUpdate {
                    std::vector<FinishedItem> done;
                    ProgressTickUpdate upd;
                    {
                        const std::lock_guard<std::mutex> lock(bs->mutex);
                        done.swap(bs->finished);
                        if (!canceling && bs->started != bs->shownStarted) {
                            bs->shownStarted = bs->started;
                            upd.statusText = "Deleting " + std::to_string(std::min(bs->started, bs->batch.size())) +
                                    " of " + std::to_string(bs->batch.size()) + ": " + bs->startedName;
                        }
                    }

                    std::vector<std::filesystem::path> gone;
                    for (FinishedItem& item : done) {
                        bs->processed++;
                        if (item.outcome == platform::DeleteOutcome::Deleted) {
                            gone.push_back(std::move(item.path));
                            continue;
                        }
                        log(item.error);
                        if (item.outcome == platform::DeleteOutcome::NoRecycleBin) {
                            bs->noRecycleBin.push_back(std::move(item.path));
                        } else {
                            op->result.failed++;
                        }
                    }
                    if (!gone.empty()) {
                        favorites.removeBatch(gone);
                        invalidateFavoritesCache();
                        syncFavoritesToSiblingWindows();
                        bs->gridStale = folderIndex.removeFiles(gone) > 0 || bs->gridStale;
                        (mode == platform::DeleteMode::Permanent ? op->result.permanent : op->result.recycled) += gone.size();
                        op->result.deleted.insert(op->result.deleted.end(), gone.begin(), gone.end());
                    }

                    const auto now = std::chrono::steady_clock::now();
                    if (bs->gridStale && thumbnailMode && now - bs->lastGridRefresh >= std::chrono::milliseconds(100)) {
                        bs->lastGridRefresh = now;
                        bs->gridStale = false;
                        refreshGrid();
                    }
                    upd.barPos = static_cast<int>(bs->processed * 1000u);
                    return upd;
                },
                [op, bs, onBatchDone = std::move(onBatchDone)](const bool cancelled) mutable {
                    op->result.cancelled = op->result.cancelled || cancelled;
                    if (onBatchDone) onBatchDone(std::move(bs->noRecycleBin));
                },
                op->showProgressAfterMs);
    };

    runBatch(paths, platform::DeleteMode::RecycleBin,
            [this, op, runBatch, finishAll](std::vector<std::filesystem::path> noRecycleBin) mutable {
                if (noRecycleBin.empty() || op->result.cancelled) {
                    finishAll();
                    return;
                }
                const std::string what = (noRecycleBin.size() == 1)
                        ? "\"" + utf8FromPath(noRecycleBin[0].filename()) + "\""
                        : countText(noRecycleBin.size(), "item", "items");
                openConfirmModal(
                        ModalTone::Danger,
                        "Delete Permanently?",
                        what + " can't go to the Recycle Bin. Delete permanently instead? This can't be undone.",
                        "Delete Permanently",
                        "Cancel",
                        [op, runBatch, finishAll, remaining = std::move(noRecycleBin)](const bool accepted) mutable {
                            if (accepted) {
                                runBatch(std::move(remaining), platform::DeleteMode::Permanent,
                                        [finishAll](std::vector<std::filesystem::path>) { finishAll(); });
                            } else {
                                op->result.keptNoRecycleBin = remaining.size();
                                finishAll();
                            }
                        });
            });
}

void ExplorerWindow::showDeleteResult(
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

void ExplorerWindow::renameCurrentFile() {
    if (transferInProgress || modalActive || showingEmptyMessage) return;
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

    openInputModal(
            ModalTone::Positive,
            isDir ? "Rename Folder" : "Rename File",
            isDir ? "Enter a new name for this folder:" : "Enter a new filename:",
            oldName,
            /*selectStemOnly=*/!isDir,
            "Rename",
            [target, trimName](const std::string& raw) -> std::string {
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
            },
            [this, target, isDir, oldName, trimName](const std::optional<std::string> newNameOpt) {
                if (!newNameOpt.has_value()) return;
                const std::string newName = trimName(*newNameOpt);
                if (newName.empty() || newName == oldName) return;

                const std::filesystem::path newPath = target.parent_path() / pathFromUtf8(newName);
                std::error_code ec;
                std::filesystem::rename(target, newPath, ec);
                if (ec) {
                    openConfirmModal(ModalTone::Danger, "Rename Failed",
                            "Could not rename \"" + oldName + "\": " + ec.message(), "OK", "");
                    return;
                }

                const std::filesystem::path resolvedNew = resolveFullPathKeepLink(newPath);
                if (isDir) {
                    if (favorites.renameDirectory(target, resolvedNew) > 0) {
                        invalidateFavoritesCache();
                        syncFavoritesToSiblingWindows();
                    }
                } else {
                    if (favorites.rename(target, resolvedNew)) {
                        invalidateFavoritesCache();
                        syncFavoritesToSiblingWindows();
                    }
                    for (auto& p : similarGroupedPaths) {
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
                log("Renamed " + oldName + " -> " + newName);
            });
}

void ExplorerWindow::buildMetadataTitleAndText(std::string& outTitle, std::string& outText) const {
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

void ExplorerWindow::refreshMetadataWindow() {
    if (!windowHost.isMetadataWindowOpen()) return;
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    windowHost.updateMetadataWindow(title, text);
}

void ExplorerWindow::openMetadataWindow() {
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    windowHost.openMetadataWindow(toPlatformRect(mon), title, text);
}

void ExplorerWindow::closeMetadataWindow() {
    windowHost.closeMetadataWindow(activeSlot);
}

void ExplorerWindow::toggleMetadataWindow() {
    if (windowHost.isMetadataWindowOpen()) {
        closeMetadataWindow();
        log("Metadata window: closed");
    } else {
        openMetadataWindow();
        log("Metadata window: opened");
    }
}

void ExplorerWindow::moveFavorites() {
    if (transferInProgress || modalActive) return;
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

    struct CompletedMoveEvent {
        std::filesystem::path src;
        std::filesystem::path finalDest;
        platform::MoveFileOutcome outcome = platform::MoveFileOutcome::Failed;
        std::string error;
    };

    struct MoveState {
        std::vector<std::filesystem::path> list;
        std::filesystem::path destDir;
        bool destIsCurrentDir = false;
        std::unordered_set<std::string> pendingKeys;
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
    };

    auto st = std::make_shared<MoveState>();
    st->list = list;
    st->destDir = destDir;
    st->destIsCurrentDir = destIsCurrentDir;
    st->pendingKeys.reserve(list.size());
    for (const std::filesystem::path& item : list) {
        st->pendingKeys.insert(FavoritesStore::normalizeKey(item));
    }

    startProgressTask(
            ModalTone::Custom,
            "Moving Favorites",
            "Preparing...",
            st->list.size(),
            [st](const std::atomic<bool>& cancelRequested) {
                platform::MoveProgressCallbacks progressCtx{&cancelRequested, &st->currentFileSubProgress};
                for (size_t i = 0; i < st->list.size(); i++) {
                    if (cancelRequested.load(std::memory_order_relaxed)) {
                        break;
                    }
                    const std::filesystem::path& src = st->list[i];
                    st->currentFileSubProgress.store(0, std::memory_order_relaxed);
                    {
                        const std::lock_guard<std::mutex> lock(st->eventMutex);
                        st->activeFileIndex = i;
                        st->activeFilename = utf8FromPath(src.filename());
                    }

                    std::filesystem::path finalDest;
                    std::string moveError;
                    const platform::MoveFileOutcome outcome = platform::moveFilePreservingTimestamps(
                            src, st->destDir, finalDest, moveError, &progressCtx);
                    {
                        const std::lock_guard<std::mutex> lock(st->eventMutex);
                        st->completedEvents.push_back({src, std::move(finalDest), outcome, std::move(moveError)});
                    }
                    if (outcome == platform::MoveFileOutcome::Cancelled) {
                        break;
                    }
                }
            },
            [this, st](const bool doneNow, const bool cancelingNow) -> ProgressTickUpdate {
                std::vector<CompletedMoveEvent> batch;
                std::string currentNameCopy;
                size_t dispIdx = static_cast<size_t>(-1);
                {
                    const std::lock_guard<std::mutex> lock(st->eventMutex);
                    batch.swap(st->completedEvents);
                    currentNameCopy = st->activeFilename;
                    dispIdx = st->activeFileIndex;
                }

                bool thumbNeedsUpdate = false;
                std::vector<std::filesystem::path> goneFavs;
                std::vector<std::filesystem::path> goneFolder;
                goneFavs.reserve(batch.size());
                goneFolder.reserve(batch.size());

                for (const CompletedMoveEvent& ev : batch) {
                    st->pendingKeys.erase(FavoritesStore::normalizeKey(ev.src));
                    if (ev.outcome == platform::MoveFileOutcome::Cancelled) {
                        st->cancelled = true;
                        continue;
                    }
                    st->processedCount++;
                    if (ev.outcome == platform::MoveFileOutcome::Missing) {
                        goneFavs.push_back(ev.src);
                        goneFolder.push_back(ev.src);
                        continue;
                    }
                    if (ev.outcome == platform::MoveFileOutcome::Failed) {
                        st->failedCount++;
                        log(ev.error);
                        continue;
                    }

                    const bool actuallyRelocated = !pathsEqual(ev.src, ev.finalDest);
                    if (actuallyRelocated) {
                        st->movedCount++;
                        goneFavs.push_back(ev.src);
                        goneFolder.push_back(ev.src);
                        if (st->destIsCurrentDir) {
                            st->anyMovedIntoCurrentDir = true;
                        }
                        if (!thumbnailMode && !currentFilePath.empty() && pathsEqual(ev.src, currentFilePath)) {
                            if (!loadNextNonPendingImage(st->pendingKeys)) {
                                st->currentImageMoved = true;
                            }
                        }
                    } else if (thumbnailMode) {
                        starDirty = true;
                        thumbNeedsUpdate = true;
                    }
                }

                if (!goneFavs.empty()) {
                    favorites.removeBatch(goneFavs);
                    invalidateFavoritesCache();
                    syncFavoritesToSiblingWindows();
                }
                if (!goneFolder.empty()) {
                    if (folderIndex.removeFiles(goneFolder) > 0 && thumbnailMode) {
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
                    uiDirty = true;
                    needsRender = true;
                }

                ProgressTickUpdate upd;
                if (!cancelingNow && dispIdx != st->lastDisplayedIndex && dispIdx < st->list.size()) {
                    st->lastDisplayedIndex = dispIdx;
                    upd.statusText = "Moving " + std::to_string(dispIdx + 1) + " of "
                            + std::to_string(st->list.size()) + ": " + currentNameCopy;
                }
                const int sub = doneNow
                        ? 0
                        : std::clamp(st->currentFileSubProgress.load(std::memory_order_relaxed), 0, 1000);
                upd.barPos = std::min(
                        static_cast<int>(st->list.size() * 1000u),
                        static_cast<int>(st->processedCount * 1000u) + sub);
                return upd;
            },
            [this, st](const bool taskCancelled) {
                if (taskCancelled) st->cancelled = true;
                folderWatcher.clearPending();

                if (st->anyMovedIntoCurrentDir) {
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
                } else if (st->currentImageMoved) {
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

                windowHost.focusSlot(activeSlot);

                log("Moved " + std::to_string(st->movedCount) + " favorite(s) to " + utf8FromPath(st->destDir)
                        + (st->cancelled ? " (canceled)" : "")
                        + (st->failedCount > 0 ? (" (" + std::to_string(st->failedCount) + " failed)") : ""));

                if (st->failedCount > 0 && st->movedCount == 0) {
                    showToast("Move Failed",
                            "Could not move " + countText(static_cast<size_t>(st->failedCount), "favorite", "favorites") + ".",
                            ModalTone::Danger, 3200);
                } else if (st->movedCount > 0 || st->failedCount > 0) {
                    std::string text = countText(static_cast<size_t>(st->movedCount), "favorite", "favorites") + " moved";
                    if (st->failedCount > 0) {
                        text += " (" + std::to_string(st->failedCount) + " failed)";
                    }
                    if (st->cancelled) {
                        text += " (canceled)";
                    }
                    showToast(
                            st->failedCount > 0 ? "Moved With Errors" : "Favorites Moved",
                            text,
                            st->failedCount > 0 ? ModalTone::Warning : ModalTone::Positive,
                            3000);
                }
            });
}

void ExplorerWindow::checkForDuplicates() {
    if (transferInProgress || modalActive || showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = withoutLinks(folderIndex.allFiles());
    log("Check for Duplicates started (images=" + std::to_string(files.size()) + ")");
    if (files.size() < 2) {
        openConfirmModal(ModalTone::Info, "Check for Duplicates",
                "No duplicate images were found in this folder.", "OK", "");
        return;
    }

    const std::string scanPrompt =
            "Scan " + std::to_string(files.size()) + " images in \"" +
            utf8FromPath(activeFolderPath().filename().empty() ? activeFolderPath() : activeFolderPath().filename()) +
            "\" for exact duplicates?";
    openConfirmModal(ModalTone::Positive, "Scan for Duplicates?", scanPrompt, "Scan", "Cancel",
            [this, files](const bool accepted) {
                if (!accepted) return;

                struct FileMeta {
                    std::filesystem::path path;
                    uint64_t size = 0;
                    uint64_t lastWriteTime = UINT64_MAX;
                    uint64_t creationTime = UINT64_MAX;
                };
                struct DuplicateItem {
                    std::filesystem::path path;
                    std::filesystem::path keptPath;
                    uint64_t size = 0;
                };
                struct DupScanState {
                    std::vector<FileMeta> candidates;
                    std::mutex scanMutex;
                    std::string scanFilename;
                    std::atomic<size_t> nextCandidate{0};
                    std::atomic<size_t> scanCompleted{0};
                    std::unordered_map<std::string, std::vector<FileMeta>> byHash;
                    size_t lastScanDisp = static_cast<size_t>(-1);
                };

                // Stage 1: Group by exact file size so uniquely sized files never need to be read.
                std::unordered_map<uint64_t, std::vector<FileMeta>> bySize;
                bySize.reserve(files.size());
                for (const std::filesystem::path& p : files) {
                    const platform::FileTimes ft = platform::queryFileTimes(p);
                    if (!ft.valid) continue;
                    bySize[ft.sizeBytes].push_back({p, ft.sizeBytes, ft.lastWriteTicks, ft.creationTicks});
                }

                auto st = std::make_shared<DupScanState>();
                for (auto& [sz, group] : bySize) {
                    if (group.size() >= 2) {
                        for (auto& item : group) {
                            st->candidates.push_back(std::move(item));
                        }
                    }
                }

                if (st->candidates.empty()) {
                    openConfirmModal(ModalTone::Info, "Check for Duplicates",
                            "No duplicate images were found in this folder.", "OK", "");
                    return;
                }

                // Stage 2: Compute SHA-256 checksums across CPU cores for all size-matched candidates.
                startProgressTask(
                        ModalTone::Info,
                        "Checking for Duplicates",
                        "Preparing...",
                        st->candidates.size(),
                        [st](const std::atomic<bool>& cancelRequested) {
                            const unsigned int hw = std::thread::hardware_concurrency();
                            const size_t threadCount = std::min<size_t>(
                                    st->candidates.size(),
                                    static_cast<size_t>(std::clamp(hw == 0 ? 4u : hw, 2u, 8u)));

                            std::vector<std::thread> scanWorkers;
                            scanWorkers.reserve(threadCount);
                            for (size_t t = 0; t < threadCount; t++) {
                                scanWorkers.emplace_back([st, &cancelRequested]() {
                                    try {
                                        for (;;) {
                                            if (cancelRequested.load(std::memory_order_relaxed)) break;
                                            const size_t i = st->nextCandidate.fetch_add(1, std::memory_order_relaxed);
                                            if (i >= st->candidates.size()) break;
                                            {
                                                const std::lock_guard<std::mutex> lock(st->scanMutex);
                                                st->scanFilename = utf8FromPath(st->candidates[i].path.filename());
                                            }
                                            if (auto digest = platform::computeFileSha256(st->candidates[i].path, &cancelRequested, nullptr)) {
                                                std::string key(reinterpret_cast<const char*>(digest->data()), digest->size());
                                                const std::lock_guard<std::mutex> lock(st->scanMutex);
                                                st->byHash[std::move(key)].push_back(st->candidates[i]);
                                            }
                                            st->scanCompleted.fetch_add(1, std::memory_order_relaxed);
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
                        [st](const bool, const bool canceling) -> ProgressTickUpdate {
                            ProgressTickUpdate upd;
                            const size_t doneCount = st->scanCompleted.load(std::memory_order_relaxed);
                            const size_t shownIdx = std::min(doneCount + 1, st->candidates.size());
                            if (!canceling && doneCount != st->lastScanDisp) {
                                st->lastScanDisp = doneCount;
                                std::string name;
                                {
                                    const std::lock_guard<std::mutex> lock(st->scanMutex);
                                    name = st->scanFilename;
                                }
                                upd.statusText = "Checking " + std::to_string(shownIdx) + " of "
                                        + std::to_string(st->candidates.size()) + (name.empty() ? "" : (": " + name));
                            }
                            upd.barPos = static_cast<int>(std::min(doneCount, st->candidates.size()) * 1000u);
                            return upd;
                        },
                        [this, st](const bool cancelled) {
                            if (cancelled) {
                                windowHost.focusSlot(activeSlot);
                                return;
                            }

                            auto duplicates = std::make_shared<std::vector<DuplicateItem>>();
                            size_t duplicateGroups = 0;
                            uint64_t totalDuplicateBytes = 0;

                            for (auto& [hashKey, group] : st->byHash) {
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
                                    duplicates->push_back({group[i].path, kept, group[i].size});
                                    totalDuplicateBytes += group[i].size;
                                }
                            }

                            if (duplicates->empty()) {
                                openConfirmModal(ModalTone::Info, "Check for Duplicates",
                                        "No duplicate images were found in this folder.", "OK", "");
                                return;
                            }

                            const std::string dupWord = (duplicates->size() == 1) ? "duplicate image" : "duplicate images";
                            const std::string grpWord = (duplicateGroups == 1) ? "group" : "groups";
                            const std::string prompt =
                                    "Found " + std::to_string(duplicates->size()) + " " + dupWord +
                                    " across " + std::to_string(duplicateGroups) + " " + grpWord +
                                    " (" + formatBytes(totalDuplicateBytes) + "). The oldest copy of each image will be kept.";

                            openConfirmModal(ModalTone::Danger, "Delete Duplicates?", prompt, "Delete Duplicates", "Cancel",
                                    [this, duplicates](const bool confirmDelete) {
                                        if (!confirmDelete) return;
                                        std::vector<std::filesystem::path> dupPaths;
                                        dupPaths.reserve(duplicates->size());
                                        for (const DuplicateItem& item : *duplicates) {
                                            dupPaths.push_back(item.path);
                                        }
                                        deletePaths(dupPaths, "Deleting Duplicates", 0,
                                                [this, duplicates](const DeleteResult& result) {
                                                    if (!thumbnailMode) {
                                                        const auto wasDeleted = [&](const std::filesystem::path& p) {
                                                            return std::any_of(result.deleted.begin(), result.deleted.end(),
                                                                    [&](const std::filesystem::path& d) { return pathsEqual(d, p); });
                                                        };
                                                        const auto shown = std::find_if(duplicates->begin(), duplicates->end(),
                                                                [&](const DuplicateItem& item) { return pathsEqual(item.path, currentFilePath); });
                                                        if (shown != duplicates->end() && wasDeleted(shown->path)) {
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
                                                });
                                    });
                        });
            });
}

void ExplorerWindow::checkForSimilarImages() {
    if (transferInProgress || modalActive || showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = withoutLinks(folderIndex.allFiles());
    log("Find Visually Similar started (images=" + std::to_string(files.size()) + ")");
    if (files.size() < 2) {
        openConfirmModal(ModalTone::Info, "Find Visually Similar",
                "Need at least 2 images in this folder to compare.", "OK", "");
        return;
    }

    const std::string folderLabel = utf8FromPath(
            activeFolderPath().filename().empty() ? activeFolderPath() : activeFolderPath().filename());
    const std::string scanPrompt =
            "Analyze " + std::to_string(files.size()) + " images in \"" + folderLabel +
            "\" using perceptual hashing to group visually similar images side-by-side for review?";
    openConfirmModal(ModalTone::Custom, "Find Visually Similar?", scanPrompt, "Scan", "Cancel",
            [this, files](const bool accepted) {
                if (!accepted) return;

                struct SimilarScanState {
                    std::vector<std::filesystem::path> files;
                    std::vector<SimilarCandidate> metas;
                    std::mutex scanMutex;
                    std::string scanFilename;
                    std::atomic<size_t> nextIdx{0};
                    std::atomic<size_t> completed{0};
                    size_t lastDisp = static_cast<size_t>(-1);
                };

                auto st = std::make_shared<SimilarScanState>();
                st->files = files;
                st->metas.resize(files.size());

                startProgressTask(
                        ModalTone::Custom,
                        "Finding Visually Similar Images",
                        "Preparing...",
                        st->files.size(),
                        [st](const std::atomic<bool>& cancelRequested) {
                            const unsigned int hw = std::thread::hardware_concurrency();
                            const size_t threadCount = std::min<size_t>(
                                    st->files.size(),
                                    static_cast<size_t>(std::clamp(hw == 0 ? 4u : hw, 2u, 8u)));

                            std::vector<std::thread> workers;
                            workers.reserve(threadCount);
                            for (size_t t = 0; t < threadCount; t++) {
                                workers.emplace_back([st, &cancelRequested]() {
                                    try {
                                        for (;;) {
                                            if (cancelRequested.load(std::memory_order_relaxed)) break;
                                            const size_t i = st->nextIdx.fetch_add(1, std::memory_order_relaxed);
                                            if (i >= st->files.size()) break;
                                            const std::filesystem::path& p = st->files[i];
                                            {
                                                const std::lock_guard<std::mutex> lock(st->scanMutex);
                                                st->scanFilename = utf8FromPath(p.filename());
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

                                            // Fast path: reuse cached thumbnail PNG only when its embedded source stamp matches!
                                            LoadedImage img;
                                            const std::filesystem::path thumbPath = ThumbCache::cachePathFor(p);
                                            if (ThumbGenerator::isThumbCacheFresh(thumbPath, p)) {
                                                img = decodeImageFile(thumbPath);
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
                                            st->metas[i] = std::move(vm);
                                            st->completed.fetch_add(1, std::memory_order_relaxed);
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
                        [st](const bool, const bool canceling) -> ProgressTickUpdate {
                            ProgressTickUpdate upd;
                            const size_t doneCount = st->completed.load(std::memory_order_relaxed);
                            const size_t shownIdx = std::min(doneCount + 1, st->files.size());
                            if (!canceling && doneCount != st->lastDisp) {
                                st->lastDisp = doneCount;
                                std::string name;
                                {
                                    const std::lock_guard<std::mutex> lock(st->scanMutex);
                                    name = st->scanFilename;
                                }
                                upd.statusText = "Analyzing " + std::to_string(shownIdx) + " of "
                                        + std::to_string(st->files.size()) + (name.empty() ? "" : (": " + name));
                            }
                            upd.barPos = static_cast<int>(std::min(doneCount, st->files.size()) * 1000u);
                            return upd;
                        },
                        [this, st](const bool cancelled) {
                            windowHost.focusSlot(activeSlot);
                            if (cancelled) return;

                            const std::vector<SimilarGroup> groups = groupSimilarImages(st->metas);
                            const size_t groupCount = groups.size();
                            auto grouped = std::make_shared<std::vector<std::filesystem::path>>();
                            for (const SimilarGroup& group : groups) {
                                for (const size_t idx : group.members) {
                                    grouped->push_back(st->files[idx]);
                                }
                            }

                            if (groupCount == 0) {
                                openConfirmModal(ModalTone::Info, "Find Visually Similar",
                                        "No visually similar images were found in this folder.", "OK", "");
                                return;
                            }

                            const std::string grpWord = (groupCount == 1) ? "similar group" : "similar groups";
                            const std::string prompt =
                                    "Found " + std::to_string(grouped->size()) + " visually similar images across " +
                                    std::to_string(groupCount) + " " + grpWord + ". "
                                    "Show them grouped side-by-side in the grid so you can inspect them manually?";

                            openConfirmModal(ModalTone::Custom, "Visually Similar Images Found", prompt, "Show Grouped", "Cancel",
                                    [this, grouped, groupCount](const bool showGrouped) {
                                        if (!showGrouped) return;
                                        similarReviewActive = true;
                                        similarGroupedPaths = std::move(*grouped);
                                        similarGroupCount = groupCount;
                                        if (!thumbnailMode) {
                                            enterThumbnailMode();
                                        }
                                        applyActiveFiltersAndRefresh(true);
                                        showToast("Similar Review Active",
                                                std::to_string(similarGroupCount) + " groups shown · Inspect manually or press Esc to exit",
                                                ModalTone::Custom, 3200);
                                    });
                        });
            });
}

void ExplorerWindow::extractArchives(const std::vector<std::filesystem::path>& archives, const int mode) {
    if (transferInProgress || modalActive || archives.empty()) return;

    std::vector<std::filesystem::path> targets;
    targets.reserve(archives.size());
    for (const std::filesystem::path& p : archives) {
        if (CompressedFile::isSupportedArchive(p)) {
            targets.push_back(p);
        }
    }
    if (targets.empty()) return;

    std::filesystem::path pickedDest;
    if (mode == 2) {
        const auto chosen = platform::pickFolderDialog(activeWindow(), "Extract Archive", "Extract Here");
        if (!chosen.has_value() || chosen->empty()) return;
        pickedDest = *chosen;
    }

    struct ExtractState {
        std::vector<std::filesystem::path> archives;
        int mode = 0;
        std::filesystem::path pickedDest;
        std::mutex mu;
        std::string currentEntry;
        std::string lastError;
        std::filesystem::path lastDestDir;
        std::atomic<int> progress0To100000{0};
        std::atomic<size_t> succeeded{0};
        std::atomic<size_t> failed{0};
        std::string lastDisplayedStatus;
    };

    auto st = std::make_shared<ExtractState>();
    st->archives = std::move(targets);
    st->mode = mode;
    st->pickedDest = std::move(pickedDest);

    const std::string title = (st->archives.size() == 1) ? "Extracting Archive" : "Extracting Archives";
    const std::string initStatus = "Extracting " + utf8FromPath(st->archives[0].filename()) + "...";

    startProgressTask(
            ModalTone::Positive,
            title,
            initStatus,
            /*totalCount=*/100,
            [st](const std::atomic<bool>& cancelRequested) {
                const size_t n = st->archives.size();
                for (size_t i = 0; i < n; ++i) {
                    if (cancelRequested.load(std::memory_order_relaxed)) break;
                    const std::filesystem::path& arcPath = st->archives[i];
                    std::filesystem::path destDir;
                    if (st->mode == 2) {
                        destDir = st->pickedDest;
                    } else if (st->mode == 1) {
                        destDir = CompressedFile::uniqueOutputPath(
                                arcPath.parent_path(),
                                CompressedFile::defaultExtractFolderName(arcPath),
                                "");
                    } else {
                        destDir = arcPath.parent_path();
                    }

                    {
                        const std::lock_guard<std::mutex> lock(st->mu);
                        st->currentEntry = utf8FromPath(arcPath.filename());
                    }

                    auto cf = CompressedFile::open(arcPath);
                    if (!cf) {
                        st->failed.fetch_add(1, std::memory_order_relaxed);
                        const std::lock_guard<std::mutex> lock(st->mu);
                        st->lastError = "Unsupported archive format: " + utf8FromPath(arcPath.filename());
                        continue;
                    }

                    ArchiveProgressCallbacks cb;
                    cb.cancelRequested = &cancelRequested;
                    cb.onProgress = [st, i, n](const size_t completed, const size_t total, const std::string& entry) {
                        {
                            const std::lock_guard<std::mutex> lock(st->mu);
                            if (!entry.empty()) st->currentEntry = entry;
                        }
                        double frac = 0.0;
                        if (total > 0) {
                            frac = std::clamp(static_cast<double>(completed) / static_cast<double>(total), 0.0, 1.0);
                        } else if (completed > 0) {
                            // Streaming archive without pre-known entry count: asymptotically approach 0.92.
                            frac = 0.92 * (1.0 - std::exp(-static_cast<double>(completed) / 40.0));
                        }
                        const double overall = (static_cast<double>(i) + frac) / static_cast<double>(n);
                        st->progress0To100000.store(
                                std::clamp(static_cast<int>(std::lround(overall * 100000.0)), 0, 100000),
                                std::memory_order_relaxed);
                    };

                    std::string err;
                    if (cf->extractTo(destDir, cb, err)) {
                        st->succeeded.fetch_add(1, std::memory_order_relaxed);
                        const std::lock_guard<std::mutex> lock(st->mu);
                        st->lastDestDir = destDir;
                    } else if (!cancelRequested.load(std::memory_order_relaxed)) {
                        st->failed.fetch_add(1, std::memory_order_relaxed);
                        const std::lock_guard<std::mutex> lock(st->mu);
                        st->lastError = err.empty() ? ("Failed to extract " + utf8FromPath(arcPath.filename())) : err;
                    }
                    const double overallAfter = static_cast<double>(i + 1) / static_cast<double>(n);
                    st->progress0To100000.store(
                            std::clamp(static_cast<int>(std::lround(overallAfter * 100000.0)), 0, 100000),
                            std::memory_order_relaxed);
                }
            },
            [st](const bool, const bool canceling) -> ProgressTickUpdate {
                ProgressTickUpdate upd;
                upd.barPos = st->progress0To100000.load(std::memory_order_relaxed);
                if (!canceling) {
                    std::string entry;
                    {
                        const std::lock_guard<std::mutex> lock(st->mu);
                        entry = st->currentEntry;
                    }
                    std::string status = entry.empty() ? "Extracting..." : ("Extracting: " + entry);
                    if (status != st->lastDisplayedStatus) {
                        st->lastDisplayedStatus = status;
                        upd.statusText = std::move(status);
                    }
                }
                return upd;
            },
            [this, st](const bool cancelled) {
                windowHost.focusSlot(activeSlot);
                if (thumbnailMode) {
                    refreshCurrentFolder();
                } else {
                    folderIndex.refresh(std::nullopt);
                }
                const size_t okCount = st->succeeded.load(std::memory_order_relaxed);
                const size_t failCount = st->failed.load(std::memory_order_relaxed);
                std::string err;
                std::filesystem::path destDir;
                {
                    const std::lock_guard<std::mutex> lock(st->mu);
                    err = st->lastError;
                    destDir = st->lastDestDir;
                }
                if (cancelled) {
                    showToast("Extraction Cancelled",
                            okCount > 0 ? (std::to_string(okCount) + " completed before cancel") : std::string{},
                            ModalTone::Warning, 2600);
                } else if (failCount > 0) {
                    showToast("Extraction Failed", err, ModalTone::Danger, 3800);
                } else if (okCount == 1) {
                    const std::string destName = utf8FromPath(
                            destDir.filename().empty() ? destDir : destDir.filename());
                    showToast("Archive Extracted", "Extracted to " + destName, ModalTone::Positive, 2600);
                } else {
                    showToast("Archives Extracted",
                            std::to_string(okCount) + " archives extracted", ModalTone::Positive, 2600);
                }
            });
}

void ExplorerWindow::compressPathsToZip(const std::vector<std::filesystem::path>& sources) {
    if (transferInProgress || modalActive || sources.empty()) return;

    std::filesystem::path destDir = sources[0].parent_path();
    if (destDir.empty()) destDir = activeFolderPath();
    if (destDir.empty()) return;

    std::string baseName;
    if (sources.size() == 1) {
        std::error_code ec;
        const bool isDir = std::filesystem::is_directory(sources[0], ec) && !ec;
        baseName = isDir ? utf8FromPath(sources[0].filename()) : utf8FromPath(sources[0].stem());
    } else {
        baseName = utf8FromPath(destDir.filename());
    }
    if (baseName.empty()) baseName = "Archive";

    const std::filesystem::path destZip = CompressedFile::uniqueOutputPath(destDir, baseName, ".zip");

    struct ZipState {
        std::vector<std::filesystem::path> sources;
        std::filesystem::path destZip;
        std::mutex mu;
        std::string currentEntry;
        std::string error;
        std::atomic<int> progress0To100000{0};
        std::atomic<bool> ok{false};
        std::string lastDisplayedStatus;
    };

    auto st = std::make_shared<ZipState>();
    st->sources = sources;
    st->destZip = destZip;

    startProgressTask(
            ModalTone::Custom,
            "Creating Zip Archive",
            "Preparing " + utf8FromPath(destZip.filename()) + "...",
            /*totalCount=*/100,
            [st](const std::atomic<bool>& cancelRequested) {
                ArchiveProgressCallbacks cb;
                cb.cancelRequested = &cancelRequested;
                cb.onProgress = [st](const size_t completed, const size_t total, const std::string& entry) {
                    {
                        const std::lock_guard<std::mutex> lock(st->mu);
                        if (!entry.empty()) st->currentEntry = entry;
                    }
                    if (total > 0) {
                        const double frac = std::clamp(
                                static_cast<double>(completed) / static_cast<double>(total), 0.0, 1.0);
                        st->progress0To100000.store(
                                std::clamp(static_cast<int>(std::lround(frac * 100000.0)), 0, 100000),
                                std::memory_order_relaxed);
                    }
                };
                std::string err;
                ZipFile zf(st->destZip);
                const bool ok = zf.compress(st->sources, cb, err);
                st->ok.store(ok, std::memory_order_relaxed);
                if (!ok) {
                    const std::lock_guard<std::mutex> lock(st->mu);
                    st->error = std::move(err);
                } else {
                    st->progress0To100000.store(100000, std::memory_order_relaxed);
                }
            },
            [st](const bool, const bool canceling) -> ProgressTickUpdate {
                ProgressTickUpdate upd;
                upd.barPos = st->progress0To100000.load(std::memory_order_relaxed);
                if (!canceling) {
                    std::string entry;
                    {
                        const std::lock_guard<std::mutex> lock(st->mu);
                        entry = st->currentEntry;
                    }
                    std::string status = entry.empty()
                            ? ("Compressing " + utf8FromPath(st->destZip.filename()) + "...")
                            : ("Adding: " + entry);
                    if (status != st->lastDisplayedStatus) {
                        st->lastDisplayedStatus = status;
                        upd.statusText = std::move(status);
                    }
                }
                return upd;
            },
            [this, st](const bool cancelled) {
                windowHost.focusSlot(activeSlot);
                const bool ok = st->ok.load(std::memory_order_relaxed);
                if (ok && thumbnailMode) {
                    folderIndex.refresh(std::nullopt);
                    folderWatcher.clearPending();
                    syncThumbFilesFromFolderIndex(st->destZip, thumbSelected);
                    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
                    thumbQueueDirty = true;
                    thumbGridDirty = true;
                    starDirty = true;
                    uiDirty = true;
                    needsRender = true;
                } else if (ok) {
                    folderIndex.refresh(std::nullopt);
                }

                if (cancelled) {
                    showToast("Zip Cancelled", {}, ModalTone::Warning, 2400);
                } else if (!ok) {
                    std::string err;
                    {
                        const std::lock_guard<std::mutex> lock(st->mu);
                        err = st->error;
                    }
                    showToast("Zip Failed", err.empty() ? "Could not create archive." : err, ModalTone::Danger, 3600);
                } else {
                    showToast("Zip Created", utf8FromPath(st->destZip.filename()), ModalTone::Positive, 2600);
                }
            });
}
