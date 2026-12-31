#include "explorer/favorites_controller.hpp"
#include "explorer/explorer_window.hpp"

#include <chrono>
#include <optional>
#include <string>

void FavoritesController::removeBatch(const std::vector<std::filesystem::path>& paths) {
    store_.removeBatch(paths);
    invalidateCache();
    syncToSiblingWindows();
}

bool FavoritesController::rename(const std::filesystem::path& oldPath, const std::filesystem::path& newPath) {
    if (!store_.rename(oldPath, newPath)) return false;
    invalidateCache();
    syncToSiblingWindows();
    return true;
}

size_t FavoritesController::renameDirectory(const std::filesystem::path& oldDir, const std::filesystem::path& newDir) {
    const size_t moved = store_.renameDirectory(oldDir, newDir);
    if (moved > 0) {
        invalidateCache();
        syncToSiblingWindows();
    }
    return moved;
}

void FavoritesController::syncToSiblingWindows() {
    if (win_.runtime == nullptr) return;
    for (const auto& win : win_.runtime->windows) {
        if (!win || win.get() == &win_ || win->destroyed || win->closeRequested) continue;
        win->favorites.syncFrom(*this);
        if (win->thumbnailMode && win->filters.favoritesOnly) {
            win->filters.syncThumbFilesFromFolderIndex(std::nullopt, win->thumbSelected);
            win->thumbGrid.ensureSelectedVisible(win->active().viewportWidth, win->active().viewportHeight);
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
            win->renderer.renderSlot(win->active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
        }
    }
}

void FavoritesController::pollExternalChange(const bool force) {
    if (win_.destroyed || win_.closeRequested) return;
    const auto now = std::chrono::steady_clock::now();
    if (!force && lastPollTime_.time_since_epoch().count() != 0 &&
        (now - lastPollTime_) < std::chrono::milliseconds(250)) {
        return;
    }
    lastPollTime_ = now;
    if (!store_.reloadIfChanged()) return;

    invalidateCache();
    if (win_.thumbnailMode && win_.filters.favoritesOnly) {
        win_.filters.syncThumbFilesFromFolderIndex(std::nullopt, win_.thumbSelected);
        win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
        win_.thumbQueueDirty = true;
        win_.thumbGridDirty = true;
    } else if (win_.thumbnailMode) {
        win_.thumbGridDirty = true;
    }
    win_.starDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void FavoritesController::toggleFavorite() {
    const std::filesystem::path target = win_.activeContextFilePath();
    if (target.empty()) return;
    const std::optional<bool> toggled = store_.toggle(target);
    if (!toggled.has_value()) {
        win_.modals.showToast("Favorites Not Changed", "Could not read your favorites file. Try again in a moment.",
                ModalTone::Danger, 3000);
        return;
    }
    const bool isNowFav = *toggled;
    invalidateCache();
    if (win_.thumbnailMode && win_.filters.favoritesOnly && !isNowFav) {
        win_.filters.syncThumbFilesFromFolderIndex(std::nullopt, win_.thumbSelected);
        win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
        win_.thumbQueueDirty = true;
        win_.thumbGridDirty = true;
    } else if (win_.thumbnailMode) {
        win_.thumbGridDirty = true;
    }
    win_.starDirty = true;
    win_.needsRender = true;

    syncToSiblingWindows();

    log(std::string(isNowFav ? "Favorited: " : "Unfavorited: ") + utf8FromPath(target));
}

bool FavoritesController::hasInFolder(const std::filesystem::path& activeDir) const {
    if (activeDir.empty() || store_.empty()) return false;
    if (cachedHasFavGen_ == mutationGen_ && cachedHasFavDir_ == activeDir) {
        return cachedHasFavResult_;
    }
    const std::string activeKey = FavoritesStore::normalizeKey(activeDir);
    bool found = false;
    for (const std::filesystem::path& entry : store_.entries()) {
        const std::filesystem::path parent = stripTrailingSeparators(entry.parent_path());
        if (!parent.empty() && FavoritesStore::normalizeKey(parent) == activeKey) {
            found = true;
            break;
        }
    }
    cachedHasFavDir_ = activeDir;
    cachedHasFavGen_ = mutationGen_;
    cachedHasFavResult_ = found;
    return found;
}

bool FavoritesController::hasInFolder() const {
    return hasInFolder(win_.activeFolderPath());
}

std::vector<std::filesystem::path> FavoritesController::inCurrentFolder() const {
    const std::filesystem::path activeDir = win_.activeFolderPath();
    if (activeDir.empty() || store_.empty()) return {};
    const std::string activeKey = FavoritesStore::normalizeKey(activeDir);
    std::vector<std::filesystem::path> matching;
    for (const std::filesystem::path& entry : store_.entries()) {
        const std::filesystem::path parent = stripTrailingSeparators(entry.parent_path());
        if (!parent.empty() && FavoritesStore::normalizeKey(parent) == activeKey) {
            matching.push_back(entry);
        }
    }
    return matching;
}
