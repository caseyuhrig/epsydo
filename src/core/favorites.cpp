#include "core/favorites.hpp"
#include "core/file_utils.hpp"
#include "core/logging.hpp"
#include "platform/platform.hpp"

#include <algorithm>
#include <sstream>

std::filesystem::path FavoritesStore::filePath() {
    return platform::epsydoHomeDir() / "favorites.txt";
}

std::string FavoritesStore::normalizeKey(const std::filesystem::path& path) {
    if (path.empty()) return {};
    const std::filesystem::path normalized = file_utils::resolveFullPath(path).lexically_normal();
    std::string utf8 = file_utils::utf8FromPath(normalized);
#ifdef _WIN32
    std::replace(utf8.begin(), utf8.end(), '/', '\\');
    utf8 = file_utils::asciiLower(utf8);
#endif
    return utf8;
}

void FavoritesStore::load() {
    const std::filesystem::path path = filePath();
    const file_utils::FileStamp stamp = file_utils::readFileStamp(path);

    std::string content;
    const file_utils::ReadFileStatus status = file_utils::readTextFile(path, content);
    if (status == file_utils::ReadFileStatus::Failed) {
        // Keep the list we already have, and block saving so we never overwrite favorites we could not read.
        loadFailed_ = true;
        lastStamp_ = {};  // Try again on the next reloadIfChanged().
        app_log::logError("Could not read favorites; leaving the file alone: " + file_utils::utf8FromPath(path));
        return;
    }

    loadFailed_ = false;
    ordered_.clear();
    lookup_.clear();
    lastStamp_ = stamp;

    std::istringstream in(content);
    std::string line;
    while (std::getline(in, line)) {
        while (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) continue;

        const std::filesystem::path itemPath = file_utils::pathFromUtf8(line);
        const std::string key = normalizeKey(itemPath);
        if (key.empty() || lookup_.find(key) != lookup_.end()) continue;
        lookup_.insert(key);
        ordered_.push_back(itemPath);
    }
}

bool FavoritesStore::reloadIfChanged() {
    const std::filesystem::path path = filePath();
    const file_utils::FileStamp stamp = file_utils::readFileStamp(path);
    if (!stamp.valid) {
        if (loadFailed_ || lastStamp_.valid || !ordered_.empty()) {
            load();
            return true;
        }
        return false;
    }
    if (loadFailed_ || !lastStamp_.valid || stamp != lastStamp_) {
        load();
        return true;
    }
    return false;
}

void FavoritesStore::syncFrom(const FavoritesStore& other) {
    ordered_ = other.ordered_;
    lookup_ = other.lookup_;
    lastStamp_ = other.lastStamp_;
    loadFailed_ = other.loadFailed_;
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
    lastStamp_ = file_utils::readFileStamp(filePath());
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

    const std::filesystem::path resolved = file_utils::resolveFullPath(path);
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

    const std::filesystem::path resolvedNew = file_utils::resolveFullPath(newPath);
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

size_t FavoritesStore::renameDirectory(
        const std::filesystem::path& oldDir,
        const std::filesystem::path& newDir) {
    reloadIfChanged();
    if (loadFailed_ || oldDir.empty() || newDir.empty() || lookup_.empty()) return 0;

    auto stripTrail = [](std::filesystem::path p) {
        auto s = p.native();
        while (s.size() > 1 && (s.back() == L'\\' || s.back() == L'/')) {
            if (s.size() == 3 && s[1] == L':') break;
            s.pop_back();
        }
        return std::filesystem::path(std::move(s));
    };

    const std::filesystem::path resolvedOld = stripTrail(file_utils::resolveFullPath(oldDir));
    const std::filesystem::path resolvedNew = stripTrail(file_utils::resolveFullPath(newDir));
    const std::string oldKey = normalizeKey(resolvedOld);
    const std::string newKey = normalizeKey(resolvedNew);
    if (oldKey.empty() || newKey.empty() || oldKey == newKey) return 0;

    const std::string oldPrefix = (oldKey.back() == '\\' || oldKey.back() == '/')
            ? oldKey
            : (oldKey +
#ifdef _WIN32
               "\\"
#else
               "/"
#endif
              );

    size_t updatedCount = 0;
    std::vector<std::filesystem::path> rewritten;
    rewritten.reserve(ordered_.size());
    std::unordered_set<std::string> nextLookup;
    nextLookup.reserve(ordered_.size());

    for (const std::filesystem::path& item : ordered_) {
        std::filesystem::path nextItem = item;
        const std::string itemKey = normalizeKey(item);
        if (itemKey.size() > oldPrefix.size() && itemKey.rfind(oldPrefix, 0) == 0) {
            const auto& itemNative = item.native();
            const auto& oldNative = resolvedOld.native();
            if (itemNative.size() > oldNative.size()) {
                size_t cut = oldNative.size();
                while (cut < itemNative.size() && (itemNative[cut] == L'\\' || itemNative[cut] == L'/')) cut++;
                if (cut < itemNative.size()) {
                    nextItem = resolvedNew / std::filesystem::path(itemNative.substr(cut));
                }
            }
            updatedCount++;
        }
        const std::string finalKey = normalizeKey(nextItem);
        if (!finalKey.empty() && nextLookup.insert(finalKey).second) {
            rewritten.push_back(std::move(nextItem));
        }
    }

    if (updatedCount == 0) return 0;
    ordered_ = std::move(rewritten);
    lookup_ = std::move(nextLookup);
    save();
    return updatedCount;
}
