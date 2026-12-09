#pragma once

#include <filesystem>
#include <string>
#include <unordered_set>
#include <vector>

// Persistent insertion-ordered favorites list stored in ~/.epsydo/favorites.txt (UTF-8, one path per line).
class FavoritesStore {
public:
    static std::filesystem::path filePath();
    static std::string normalizeKey(const std::filesystem::path& path);

    void load();
    void reloadIfChanged();
    bool save() const;

    bool contains(const std::filesystem::path& path) const;
    bool toggle(const std::filesystem::path& path);
    bool remove(const std::filesystem::path& path);
    size_t removeBatch(const std::vector<std::filesystem::path>& paths);
    bool rename(const std::filesystem::path& oldPath, const std::filesystem::path& newPath);

    std::vector<std::filesystem::path> entries() const { return ordered_; }
    bool empty() const { return ordered_.empty(); }
    size_t size() const { return ordered_.size(); }

private:
    std::vector<std::filesystem::path> ordered_;
    std::unordered_set<std::string> lookup_;
    std::filesystem::file_time_type lastWriteTime_{};
    bool hasLastWriteTime_ = false;
};
