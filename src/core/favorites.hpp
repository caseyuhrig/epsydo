#pragma once

#include "core/file_utils.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

// Persistent insertion-ordered favorites list stored in ~/.epsydo/favorites.txt (UTF-8, one path per line).
class FavoritesStore {
public:
    static std::filesystem::path filePath();
    static std::string normalizeKey(const std::filesystem::path& path);

    void load();
    // Reloads favorites.txt if its modification time or byte size changed on disk.
    // Returns true if the in-memory favorites set was reloaded.
    bool reloadIfChanged();
    // Immediately copies authoritative in-memory favorites state from another window in the same process.
    void syncFrom(const FavoritesStore& other);
    // Refuses to write (returns false) while the last load failed, so unread favorites are never overwritten.
    bool save();

    bool contains(const std::filesystem::path& path) const;
    // Returns the new state, or nullopt if nothing changed because favorites could not be read.
    std::optional<bool> toggle(const std::filesystem::path& path);
    bool remove(const std::filesystem::path& path);
    size_t removeBatch(const std::vector<std::filesystem::path>& paths);
    bool rename(const std::filesystem::path& oldPath, const std::filesystem::path& newPath);
    // Rewrites all saved favorites inside oldDir (including nested subdirectories) to live under newDir.
    size_t renameDirectory(const std::filesystem::path& oldDir, const std::filesystem::path& newDir);

    std::vector<std::filesystem::path> entries() const { return ordered_; }
    bool empty() const { return ordered_.empty(); }

private:
    std::vector<std::filesystem::path> ordered_;
    std::unordered_set<std::string> lookup_;
    file_utils::FileStamp lastStamp_{};
    bool loadFailed_ = false;
};
