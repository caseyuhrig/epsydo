#include "favorites.h"
#include "file_utils.h"
#include "image_io.h"
#include "logging.h"
#include "platform.h"

#include <algorithm>
#include <sstream>

std::filesystem::path FavoritesStore::filePath() {
    return platform::epsydoHomeDir() / "favorites.txt";
}

std::string FavoritesStore::normalizeKey(const std::filesystem::path& path) {
    if (path.empty()) return {};
    const std::filesystem::path normalized = resolveFullPath(path).lexically_normal();
    std::string utf8 = file_utils::utf8FromPath(normalized);
#ifdef _WIN32
    std::replace(utf8.begin(), utf8.end(), '/', '\\');
    utf8 = file_utils::asciiLower(utf8);
#endif
    return utf8;
}

void FavoritesStore::load() {
    const std::filesystem::path path = filePath();
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(path, ec);
    const bool haveMtime = !ec;

    std::string content;
    const file_utils::ReadFileStatus status = file_utils::readTextFile(path, content);
    if (status == file_utils::ReadFileStatus::Failed) {
        // Keep the list we already have, and block saving so we never overwrite favorites we could not read.
        loadFailed_ = true;
        hasLastWriteTime_ = false;  // Try again on the next reloadIfChanged().
        app_log::logError("Could not read favorites; leaving the file alone: " + file_utils::utf8FromPath(path));
        return;
    }

    loadFailed_ = false;
    ordered_.clear();
    lookup_.clear();
    hasLastWriteTime_ = haveMtime;
    if (haveMtime) lastWriteTime_ = mtime;

    std::istringstream in(content);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) continue;

        const std::filesystem::path itemPath = pathFromUtf8(line);
        const std::string key = normalizeKey(itemPath);
        if (key.empty() || lookup_.find(key) != lookup_.end()) continue;
        lookup_.insert(key);
        ordered_.push_back(itemPath);
    }
}

void FavoritesStore::reloadIfChanged() {
    const std::filesystem::path path = filePath();
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (ec) {
        if (loadFailed_ || hasLastWriteTime_ || !ordered_.empty()) {
            load();
        }
        return;
    }
    if (!hasLastWriteTime_ || mtime != lastWriteTime_) {
        load();
    }
}

bool FavoritesStore::save() {
    if (loadFailed_) return false;
    std::string content;
    for (const std::filesystem::path& item : ordered_) {
        content += file_utils::utf8FromPath(item);
        content.push_back('\n');
    }
    if (!file_utils::writeFileAtomic(filePath(), content)) {
        app_log::logError("Could not save favorites: " + file_utils::utf8FromPath(filePath()));
        return false;
    }
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(filePath(), ec);
    if (!ec) {
        lastWriteTime_ = mtime;
        hasLastWriteTime_ = true;
    }
    return true;
}

bool FavoritesStore::contains(const std::filesystem::path& path) const {
    if (lookup_.empty() || path.empty()) return false;
    const std::string key = normalizeKey(path);
    return !key.empty() && lookup_.find(key) != lookup_.end();
}

std::optional<bool> FavoritesStore::toggle(const std::filesystem::path& path) {
    reloadIfChanged();
    if (loadFailed_ || path.empty()) return std::nullopt;

    const std::filesystem::path resolved = resolveFullPath(path);
    const std::string key = normalizeKey(resolved);
    if (key.empty()) return std::nullopt;

    if (const auto it = lookup_.find(key); it != lookup_.end()) {
        lookup_.erase(it);
        ordered_.erase(
                std::remove_if(ordered_.begin(), ordered_.end(),
                        [&](const std::filesystem::path& item) { return normalizeKey(item) == key; }),
                ordered_.end());
        save();
        return false;
    }

    lookup_.insert(key);
    ordered_.push_back(resolved);
    save();
    return true;
}

bool FavoritesStore::remove(const std::filesystem::path& path) {
    reloadIfChanged();
    if (loadFailed_ || path.empty()) return false;
    const std::string key = normalizeKey(path);
    if (key.empty()) return false;

    const auto it = lookup_.find(key);
    if (it == lookup_.end()) return false;

    lookup_.erase(it);
    ordered_.erase(
            std::remove_if(ordered_.begin(), ordered_.end(),
                    [&](const std::filesystem::path& item) { return normalizeKey(item) == key; }),
            ordered_.end());
    save();
    return true;
}

size_t FavoritesStore::removeBatch(const std::vector<std::filesystem::path>& paths) {
    reloadIfChanged();
    if (loadFailed_ || paths.empty() || lookup_.empty()) return 0;
    std::unordered_set<std::string> removedKeys;
    removedKeys.reserve(paths.size());
    for (const std::filesystem::path& path : paths) {
        if (path.empty()) continue;
        const std::string key = normalizeKey(path);
        if (key.empty()) continue;
        if (lookup_.erase(key) > 0) {
            removedKeys.insert(key);
        }
    }
    if (removedKeys.empty()) return 0;

    ordered_.erase(
            std::remove_if(ordered_.begin(), ordered_.end(),
                    [&](const std::filesystem::path& item) {
                        return removedKeys.find(normalizeKey(item)) != removedKeys.end();
                    }),
            ordered_.end());
    save();
    return removedKeys.size();
}

bool FavoritesStore::rename(const std::filesystem::path& oldPath, const std::filesystem::path& newPath) {
    reloadIfChanged();
    if (loadFailed_ || oldPath.empty() || newPath.empty() || lookup_.empty()) return false;
    const std::string oldKey = normalizeKey(oldPath);
    if (oldKey.empty()) return false;
    const auto it = lookup_.find(oldKey);
    if (it == lookup_.end()) return false;

    const std::filesystem::path resolvedNew = resolveFullPath(newPath);
    const std::string newKey = normalizeKey(resolvedNew);
    const bool duplicateTarget = !newKey.empty() && newKey != oldKey && lookup_.count(newKey) > 0;
    lookup_.erase(it);
    if (duplicateTarget || newKey.empty()) {
        ordered_.erase(
                std::remove_if(ordered_.begin(), ordered_.end(),
                        [&](const std::filesystem::path& item) { return normalizeKey(item) == oldKey; }),
                ordered_.end());
    } else {
        lookup_.insert(newKey);
        for (std::filesystem::path& item : ordered_) {
            if (normalizeKey(item) == oldKey) {
                item = resolvedNew;
                break;
            }
        }
    }
    save();
    return true;
}
