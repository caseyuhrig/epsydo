#include "favorites.h"
#include "file_utils.h"
#include "image_io.h"
#include "platform.h"

#include <algorithm>
#include <fstream>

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
    ordered_.clear();
    lookup_.clear();
    hasLastWriteTime_ = false;

    const std::filesystem::path path = filePath();
    std::error_code ec;
    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (!ec) {
        lastWriteTime_ = mtime;
        hasLastWriteTime_ = true;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in) return;

    std::string line;
    bool firstLine = true;
    while (std::getline(in, line)) {
        if (firstLine) {
            firstLine = false;
            // Strip UTF-8 BOM if a user edited favorites.txt in Notepad.
            if (line.size() >= 3 &&
                static_cast<unsigned char>(line[0]) == 0xEF &&
                static_cast<unsigned char>(line[1]) == 0xBB &&
                static_cast<unsigned char>(line[2]) == 0xBF) {
                line.erase(0, 3);
            }
        }
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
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
        if (hasLastWriteTime_ || !ordered_.empty()) {
            load();
        }
        return;
    }
    if (!hasLastWriteTime_ || mtime != lastWriteTime_) {
        load();
    }
}

bool FavoritesStore::save() const {
    std::string content;
    for (const std::filesystem::path& item : ordered_) {
        content += file_utils::utf8FromPath(item);
        content.push_back('\n');
    }
    return file_utils::writeFileAtomic(filePath(), content);
}

bool FavoritesStore::contains(const std::filesystem::path& path) const {
    if (lookup_.empty() || path.empty()) return false;
    const std::string key = normalizeKey(path);
    return !key.empty() && lookup_.find(key) != lookup_.end();
}

bool FavoritesStore::toggle(const std::filesystem::path& path) {
    reloadIfChanged();
    if (path.empty()) return false;

    const std::filesystem::path resolved = resolveFullPath(path);
    const std::string key = normalizeKey(resolved);
    if (key.empty()) return false;

    if (const auto it = lookup_.find(key); it != lookup_.end()) {
        lookup_.erase(it);
        ordered_.erase(
                std::remove_if(ordered_.begin(), ordered_.end(),
                        [&](const std::filesystem::path& item) { return normalizeKey(item) == key; }),
                ordered_.end());
        if (save()) {
            std::error_code ec;
            const auto mtime = std::filesystem::last_write_time(filePath(), ec);
            if (!ec) {
                lastWriteTime_ = mtime;
                hasLastWriteTime_ = true;
            }
        }
        return false;
    }

    lookup_.insert(key);
    ordered_.push_back(resolved);
    if (save()) {
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(filePath(), ec);
        if (!ec) {
            lastWriteTime_ = mtime;
            hasLastWriteTime_ = true;
        }
    }
    return true;
}

bool FavoritesStore::remove(const std::filesystem::path& path) {
    reloadIfChanged();
    if (path.empty()) return false;
    const std::string key = normalizeKey(path);
    if (key.empty()) return false;

    const auto it = lookup_.find(key);
    if (it == lookup_.end()) return false;

    lookup_.erase(it);
    ordered_.erase(
            std::remove_if(ordered_.begin(), ordered_.end(),
                    [&](const std::filesystem::path& item) { return normalizeKey(item) == key; }),
            ordered_.end());
    if (save()) {
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(filePath(), ec);
        if (!ec) {
            lastWriteTime_ = mtime;
            hasLastWriteTime_ = true;
        }
    }
    return true;
}

size_t FavoritesStore::removeBatch(const std::vector<std::filesystem::path>& paths) {
    reloadIfChanged();
    if (paths.empty() || lookup_.empty()) return 0;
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
    if (save()) {
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(filePath(), ec);
        if (!ec) {
            lastWriteTime_ = mtime;
            hasLastWriteTime_ = true;
        }
    }
    return removedKeys.size();
}

bool FavoritesStore::rename(const std::filesystem::path& oldPath, const std::filesystem::path& newPath) {
    reloadIfChanged();
    if (oldPath.empty() || newPath.empty() || lookup_.empty()) return false;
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
    if (save()) {
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(filePath(), ec);
        if (!ec) {
            lastWriteTime_ = mtime;
            hasLastWriteTime_ = true;
        }
    }
    return true;
}
