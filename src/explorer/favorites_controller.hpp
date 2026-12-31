#pragma once

#include "core/favorites.hpp"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <vector>

struct ExplorerWindow;

// Owns per-window FavoritesStore state, folder-presence cache, cross-window
// synchronization, and external file polling for an ExplorerWindow.
class FavoritesController {
public:
    explicit FavoritesController(ExplorerWindow& win) : win_(win) {}

    bool empty() const { return store_.empty(); }
    bool contains(const std::filesystem::path& path) const { return store_.contains(path); }
    const std::vector<std::filesystem::path>& entries() const { return store_.entries(); }

    void load() {
        store_.load();
        invalidateCache();
    }

    void syncFrom(const FavoritesController& other) {
        store_.syncFrom(other.store_);
        invalidateCache();
    }

    void invalidateCache() { mutationGen_++; }

    void reloadIfChanged() {
        if (store_.reloadIfChanged()) {
            invalidateCache();
        }
    }

    void removeBatch(const std::vector<std::filesystem::path>& paths);
    bool rename(const std::filesystem::path& oldPath, const std::filesystem::path& newPath);
    size_t renameDirectory(const std::filesystem::path& oldDir, const std::filesystem::path& newDir);

    void syncToSiblingWindows();
    void pollExternalChange(bool force = false);
    void toggleFavorite();
    bool hasInFolder(const std::filesystem::path& activeDir) const;
    bool hasInFolder() const;
    std::vector<std::filesystem::path> inCurrentFolder() const;

private:
    ExplorerWindow& win_;
    FavoritesStore store_;
    uint64_t mutationGen_ = 0;
    std::chrono::steady_clock::time_point lastPollTime_{};
    mutable std::filesystem::path cachedHasFavDir_;
    mutable uint64_t cachedHasFavGen_ = UINT64_MAX;
    mutable bool cachedHasFavResult_ = false;
};
