#include "explorer_window.hpp"
#include "delete_plan.hpp"
#include "file_utils.hpp"
#include "progress_task.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// Quick deletes finish before this, so they don't flash a progress window.
constexpr int DELETE_PROGRESS_DELAY_MS = 400;

}  // namespace

// =============================================================================
// File delete (Recycle Bin / permanent) & inline rename operations
// =============================================================================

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
    cfg.confirmStyle = ModalConfirmStyle::Tone;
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
                        },
                        ModalDefaultButton::Confirm,
                        ModalConfirmStyle::Tone);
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

