#include "explorer/batch_ops_controller.hpp"
#include "explorer/explorer_window.hpp"
#include "core/compressed_file.hpp"
#include "core/delete_plan.hpp"
#include "core/file_utils.hpp"
#include "core/progress_task.hpp"
#include "media/similar_images.hpp"
#include "core/zip_file.hpp"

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

}  // namespace

// =============================================================================
// Async batch tools: move favorites, duplicate finder, similar images & archives
// =============================================================================

void BatchOpsController::moveFavorites() {
    if (win_.modals.isTransferInProgress() || win_.modals.isActive()) return;
    win_.favorites.reloadIfChanged();
    const std::vector<std::filesystem::path> list = win_.favorites.inCurrentFolder();
    if (list.empty()) {
        log("Move Favorites: no favorites in current folder");
        return;
    }

    win_.resetCursorIdle(true);
    const std::optional<std::filesystem::path> destOpt =
            platform::pickFolderDialog(win_.activeWindow(), "Move Favorites", "Move");
    win_.resetCursorIdle(true);
    if (!destOpt.has_value() || destOpt->empty()) return;

    const std::filesystem::path destDir = resolveFullPath(stripTrailingSeparators(*destOpt));
    const std::filesystem::path activeDir = win_.activeFolderPath();
    const bool destIsCurrentDir = !activeDir.empty() && pathsEqual(activeDir, destDir);
    if (destIsCurrentDir) {
        win_.modals.showToast("Already in Folder", "Favorites are already in that folder.", ModalTone::Info, 2400);
        return;
    }

    if (win_.thumbnailMode && !win_.isThumbDirectory(win_.thumbSelected) && win_.thumbSelected < win_.thumbFiles.size()) {
        win_.imageView.selectFolderIndexByPath(win_.thumbFiles[win_.thumbSelected]);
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

    win_.modals.startProgressTask(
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
                        if (!win_.thumbnailMode && !win_.currentFilePath.empty() && pathsEqual(ev.src, win_.currentFilePath)) {
                            if (!win_.imageView.loadNextNonPendingImage(st->pendingKeys)) {
                                st->currentImageMoved = true;
                            }
                        }
                    } else if (win_.thumbnailMode) {
                        win_.starDirty = true;
                        thumbNeedsUpdate = true;
                    }
                }

                if (!goneFavs.empty()) {
                    win_.favorites.removeBatch(goneFavs);
                    win_.favorites.invalidateCache();
                    win_.favorites.syncToSiblingWindows();
                }
                if (!goneFolder.empty()) {
                    if (win_.folderIndex.removeFiles(goneFolder) > 0 && win_.thumbnailMode) {
                        thumbNeedsUpdate = true;
                    }
                }

                if (thumbNeedsUpdate && win_.thumbnailMode) {
                    win_.filters.syncThumbFilesFromFolderIndex(std::nullopt, win_.thumbDirCount + win_.folderIndex.currentIndex());
                    if (win_.thumbFiles.empty()) {
                        win_.updateWindowTitle({});
                    }
                    win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
                    win_.thumbQueueDirty = true;
                    win_.thumbGridDirty = true;
                    win_.starDirty = true;
                    win_.uiDirty = true;
                    win_.needsRender = true;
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
                win_.folderWatcher.clearPending();

                if (st->anyMovedIntoCurrentDir) {
                    const std::optional<std::filesystem::path> focus = win_.thumbnailMode
                            ? (win_.thumbSelected < win_.thumbFiles.size() ? std::optional<std::filesystem::path>(win_.thumbFiles[win_.thumbSelected]) : std::nullopt)
                            : (win_.currentFilePath.empty() ? std::nullopt : std::optional<std::filesystem::path>(win_.currentFilePath));
                    win_.folderIndex.refresh(focus);
                }

                const size_t remainingCount = win_.folderIndex.imageCount();
                if (win_.thumbnailMode) {
                    win_.filters.syncThumbFilesFromFolderIndex(std::nullopt, win_.thumbDirCount + win_.folderIndex.currentIndex());
                    win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
                    win_.thumbQueueDirty = true;
                    win_.thumbGridDirty = true;
                    win_.starDirty = true;
                    win_.uiDirty = true;
                    win_.needsRender = true;
                } else if (remainingCount == 0) {
                    win_.imageView.showEmptyFolderMessage();
                } else if (st->currentImageMoved) {
                    bool loadedNext = false;
                    size_t idx = win_.folderIndex.currentIndex();
                    for (size_t attempt = 0; attempt < remainingCount; attempt++) {
                        const std::optional<std::filesystem::path> nextPath = win_.folderIndex.selectIndex(idx % remainingCount);
                        if (nextPath.has_value() && win_.imageView.loadImage(*nextPath, !win_.fullscreen, false)) {
                            loadedNext = true;
                            break;
                        }
                        idx++;
                    }
                    if (!loadedNext) {
                        win_.imageView.showEmptyFolderMessage();
                    }
                } else {
                    win_.prefetcher.requestNeighbors();
                    win_.starDirty = true;
                    win_.needsRender = true;
                }

                win_.windowHost.focusSlot(win_.surface.activeSlot);

                log("Moved " + std::to_string(st->movedCount) + " favorite(s) to " + utf8FromPath(st->destDir)
                        + (st->cancelled ? " (canceled)" : "")
                        + (st->failedCount > 0 ? (" (" + std::to_string(st->failedCount) + " failed)") : ""));

                if (st->failedCount > 0 && st->movedCount == 0) {
                    win_.modals.showToast("Move Failed",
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
                    win_.modals.showToast(
                            st->failedCount > 0 ? "Moved With Errors" : "Favorites Moved",
                            text,
                            st->failedCount > 0 ? ModalTone::Warning : ModalTone::Positive,
                            3000);
                }
            });
}

void BatchOpsController::checkForDuplicates() {
    if (win_.modals.isTransferInProgress() || win_.modals.isActive() || win_.showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = withoutLinks(win_.folderIndex.allFiles());
    log("Check for Duplicates started (images=" + std::to_string(files.size()) + ")");
    if (files.size() < 2) {
        win_.modals.openConfirmModal(ModalTone::Info, "Check for Duplicates",
                "No duplicate images were found in this folder.", "OK", "");
        return;
    }

    const std::string scanPrompt =
            "Scan " + std::to_string(files.size()) + " images in \"" +
            utf8FromPath(win_.activeFolderPath().filename().empty() ? win_.activeFolderPath() : win_.activeFolderPath().filename()) +
            "\" for exact duplicates?";
    win_.modals.openConfirmModal(ModalTone::Positive, "Scan for Duplicates?", scanPrompt, "Scan", "Cancel",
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
                    win_.modals.openConfirmModal(ModalTone::Info, "Check for Duplicates",
                            "No duplicate images were found in this folder.", "OK", "");
                    return;
                }

                // Stage 2: Compute SHA-256 checksums across CPU cores for all size-matched candidates.
                win_.modals.startProgressTask(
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
                                win_.windowHost.focusSlot(win_.surface.activeSlot);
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
                                win_.modals.openConfirmModal(ModalTone::Info, "Check for Duplicates",
                                        "No duplicate images were found in this folder.", "OK", "");
                                return;
                            }

                            const std::string dupWord = (duplicates->size() == 1) ? "duplicate image" : "duplicate images";
                            const std::string grpWord = (duplicateGroups == 1) ? "group" : "groups";
                            const std::string prompt =
                                    "Found " + std::to_string(duplicates->size()) + " " + dupWord +
                                    " across " + std::to_string(duplicateGroups) + " " + grpWord +
                                    " (" + formatBytes(totalDuplicateBytes) + "). The oldest copy of each image will be kept.";

                            win_.modals.openConfirmModal(ModalTone::Danger, "Delete Duplicates?", prompt, "Delete Duplicates", "Cancel",
                                    [this, duplicates](const bool confirmDelete) {
                                        if (!confirmDelete) return;
                                        std::vector<std::filesystem::path> dupPaths;
                                        dupPaths.reserve(duplicates->size());
                                        for (const DuplicateItem& item : *duplicates) {
                                            dupPaths.push_back(item.path);
                                        }
                                        win_.fileOps.deletePaths(dupPaths, "Deleting Duplicates", 0,
                                                [this, duplicates](const DeleteResult& result) {
                                                    if (!win_.thumbnailMode) {
                                                        const auto wasDeleted = [&](const std::filesystem::path& p) {
                                                            return std::any_of(result.deleted.begin(), result.deleted.end(),
                                                                    [&](const std::filesystem::path& d) { return pathsEqual(d, p); });
                                                        };
                                                        const auto shown = std::find_if(duplicates->begin(), duplicates->end(),
                                                                [&](const DuplicateItem& item) { return pathsEqual(item.path, win_.currentFilePath); });
                                                        if (shown != duplicates->end() && wasDeleted(shown->path)) {
                                                            if (!win_.imageView.selectFolderIndexByPath(shown->keptPath) || !win_.imageView.loadImage(shown->keptPath, !win_.fullscreen, false)) {
                                                                if (const auto next = win_.folderIndex.selectIndex(win_.folderIndex.currentIndex()); next.has_value()) {
                                                                    win_.imageView.loadImage(*next, !win_.fullscreen, false);
                                                                }
                                                            }
                                                        } else {
                                                            win_.prefetcher.requestNeighbors();
                                                            win_.starDirty = true;
                                                            win_.needsRender = true;
                                                        }
                                                    }
                                                    win_.fileOps.showDeleteResult(result, "Duplicates Removed", "", "duplicate", "duplicates");
                                                });
                                    },
                                    ModalDefaultButton::Confirm,
                                    ModalConfirmStyle::Tone);
                        });
            });
}

void BatchOpsController::checkForSimilarImages() {
    if (win_.modals.isTransferInProgress() || win_.modals.isActive() || win_.showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = withoutLinks(win_.folderIndex.allFiles());
    log("Find Visually Similar started (images=" + std::to_string(files.size()) + ")");
    if (files.size() < 2) {
        win_.modals.openConfirmModal(ModalTone::Info, "Find Visually Similar",
                "Need at least 2 images in this folder to compare.", "OK", "");
        return;
    }

    const std::string folderLabel = utf8FromPath(
            win_.activeFolderPath().filename().empty() ? win_.activeFolderPath() : win_.activeFolderPath().filename());
    const std::string scanPrompt =
            "Analyze " + std::to_string(files.size()) + " images in \"" + folderLabel +
            "\" using perceptual hashing to group visually similar images side-by-side for review?";
    win_.modals.openConfirmModal(ModalTone::Custom, "Find Visually Similar?", scanPrompt, "Scan", "Cancel",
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

                win_.modals.startProgressTask(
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
                            win_.windowHost.focusSlot(win_.surface.activeSlot);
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
                                win_.modals.openConfirmModal(ModalTone::Info, "Find Visually Similar",
                                        "No visually similar images were found in this folder.", "OK", "");
                                return;
                            }

                            const std::string grpWord = (groupCount == 1) ? "similar group" : "similar groups";
                            const std::string prompt =
                                    "Found " + std::to_string(grouped->size()) + " visually similar images across " +
                                    std::to_string(groupCount) + " " + grpWord + ". "
                                    "Show them grouped side-by-side in the grid so you can inspect them manually?";

                            win_.modals.openConfirmModal(ModalTone::Custom, "Visually Similar Images Found", prompt, "Show Grouped", "Cancel",
                                    [this, grouped, groupCount](const bool showGrouped) {
                                        if (!showGrouped) return;
                                        win_.filters.similarReviewActive = true;
                                        win_.filters.similarGroupedPaths = std::move(*grouped);
                                        win_.filters.similarGroupCount = groupCount;
                                        if (!win_.thumbnailMode) {
                                            win_.nav.enterThumbnailMode();
                                        }
                                        win_.filters.applyAndRefresh(true);
                                        win_.modals.showToast("Similar Review Active",
                                                std::to_string(win_.filters.similarGroupCount) + " groups shown · Inspect manually or press Esc to exit",
                                                ModalTone::Custom, 3200);
                                    });
                        });
            });
}

void BatchOpsController::extractArchives(const std::vector<std::filesystem::path>& archives, const int mode) {
    if (win_.modals.isTransferInProgress() || win_.modals.isActive() || archives.empty()) return;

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
        const auto chosen = platform::pickFolderDialog(win_.activeWindow(), "Extract Archive", "Extract Here");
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

    win_.modals.startProgressTask(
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
                win_.windowHost.focusSlot(win_.surface.activeSlot);
                if (win_.thumbnailMode) {
                    win_.nav.refreshCurrentFolder();
                } else {
                    win_.folderIndex.refresh(std::nullopt);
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
                    win_.modals.showToast("Extraction Cancelled",
                            okCount > 0 ? (std::to_string(okCount) + " completed before cancel") : std::string{},
                            ModalTone::Warning, 2600);
                } else if (failCount > 0) {
                    win_.modals.showToast("Extraction Failed", err, ModalTone::Danger, 3800);
                } else if (okCount == 1) {
                    const std::string destName = utf8FromPath(
                            destDir.filename().empty() ? destDir : destDir.filename());
                    win_.modals.showToast("Archive Extracted", "Extracted to " + destName, ModalTone::Positive, 2600);
                } else {
                    win_.modals.showToast("Archives Extracted",
                            std::to_string(okCount) + " archives extracted", ModalTone::Positive, 2600);
                }
            });
}

void BatchOpsController::compressPathsToZip(const std::vector<std::filesystem::path>& sources) {
    if (win_.modals.isTransferInProgress() || win_.modals.isActive() || sources.empty()) return;

    std::filesystem::path destDir = sources[0].parent_path();
    if (destDir.empty()) destDir = win_.activeFolderPath();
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

    win_.modals.startProgressTask(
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
                win_.windowHost.focusSlot(win_.surface.activeSlot);
                const bool ok = st->ok.load(std::memory_order_relaxed);
                if (ok && win_.thumbnailMode) {
                    win_.folderIndex.refresh(std::nullopt);
                    win_.folderWatcher.clearPending();
                    win_.filters.syncThumbFilesFromFolderIndex(st->destZip, win_.thumbSelected);
                    win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
                    win_.thumbQueueDirty = true;
                    win_.thumbGridDirty = true;
                    win_.starDirty = true;
                    win_.uiDirty = true;
                    win_.needsRender = true;
                } else if (ok) {
                    win_.folderIndex.refresh(std::nullopt);
                }

                if (cancelled) {
                    win_.modals.showToast("Zip Cancelled", {}, ModalTone::Warning, 2400);
                } else if (!ok) {
                    std::string err;
                    {
                        const std::lock_guard<std::mutex> lock(st->mu);
                        err = st->error;
                    }
                    win_.modals.showToast("Zip Failed", err.empty() ? "Could not create archive." : err, ModalTone::Danger, 3600);
                } else {
                    win_.modals.showToast("Zip Created", utf8FromPath(st->destZip.filename()), ModalTone::Positive, 2600);
                }
            });
}
