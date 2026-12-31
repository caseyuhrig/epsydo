#include "core/folder_index.hpp"
#include "core/file_utils.hpp"
#include "platform/platform.hpp"

#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <unordered_set>

namespace {

unsigned char toLowerAscii(const unsigned char ch) {
    if (ch >= 'A' && ch <= 'Z') return static_cast<unsigned char>(ch + ('a' - 'A'));
    return ch;
}

bool isDigitAscii(const unsigned char ch) {
    return ch >= '0' && ch <= '9';
}

// Strict-weak-ordering natural comparator (case-insensitive, numeric digit runs).
bool naturalLessUtf8(const std::string_view a, const std::string_view b) {
    size_t i = 0;
    size_t j = 0;
    while (i < a.size() && j < b.size()) {
        const auto ca = static_cast<unsigned char>(a[i]);
        const auto cb = static_cast<unsigned char>(b[j]);
        if (isDigitAscii(ca) && isDigitAscii(cb)) {
            const size_t aStart = i;
            const size_t bStart = j;
            while (i < a.size() && isDigitAscii(static_cast<unsigned char>(a[i]))) i++;
            while (j < b.size() && isDigitAscii(static_cast<unsigned char>(b[j]))) j++;

            size_t aSig = aStart;
            while (aSig < i && a[aSig] == '0') aSig++;
            size_t bSig = bStart;
            while (bSig < j && b[bSig] == '0') bSig++;

            const size_t aLen = i - aSig;
            const size_t bLen = j - bSig;
            if (aLen != bLen) return aLen < bLen;
            for (size_t k = 0; k < aLen; k++) {
                if (a[aSig + k] != b[bSig + k]) return a[aSig + k] < b[bSig + k];
            }
            continue;
        }
        const unsigned char la = toLowerAscii(ca);
        const unsigned char lb = toLowerAscii(cb);
        if (la != lb) return la < lb;
        i++;
        j++;
    }
    if (i != a.size() || j != b.size()) return i == a.size();
    return a < b;
}

std::filesystem::path normalizeDirectoryPath(const std::filesystem::path& dirPath) {
    std::filesystem::path normalized = file_utils::resolveFullPath(dirPath);
    // Strip trailing empty filename component caused by a trailing slash (e.g. "../contrib/").
    if (normalized.filename().empty() && normalized.has_parent_path() && normalized.parent_path() != normalized) {
        normalized = normalized.parent_path();
    }
    return normalized;
}

bool sameFilename(const std::filesystem::path& a, const std::filesystem::path& b) {
#ifdef _WIN32
    return file_utils::asciiLower(file_utils::utf8FromPath(a.filename())) ==
           file_utils::asciiLower(file_utils::utf8FromPath(b.filename()));
#else
    return a.filename() == b.filename();
#endif
}

bool sameDirectory(const std::filesystem::path& a, const std::filesystem::path& b) {
#ifdef _WIN32
    return file_utils::asciiLower(file_utils::utf8FromPath(a)) ==
           file_utils::asciiLower(file_utils::utf8FromPath(b));
#else
    return a == b;
#endif
}

}  // namespace

FolderIndex::~FolderIndex() {
    stop();
}

bool FolderIndex::isReady() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return ready_;
}

void FolderIndex::requestStop() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    cancelRequested_.store(true, std::memory_order_relaxed);
    readyCv_.notify_all();
}

void FolderIndex::stop() {
    requestStop();
    cancelAndJoinWorker();
}

void FolderIndex::cancelAndJoinWorker() {
    cancelRequested_.store(true, std::memory_order_relaxed);
    if (worker_.joinable()) {
        worker_.join();
    }
    cancelRequested_.store(false, std::memory_order_relaxed);
}

bool FolderIndex::isSupportedImageExtension(const std::filesystem::path& filePath) {
    return file_utils::isImagePath(filePath);
}

void FolderIndex::sortEntries(std::vector<Entry>& entries, const FolderSortOrder order, const bool ascending) {
    if (order == FolderSortOrder::LastModified) {
        std::sort(entries.begin(), entries.end(), [ascending](const Entry& a, const Entry& b) {
            if (a.hasWriteTime != b.hasWriteTime) {
                return a.hasWriteTime;
            }
            if (a.hasWriteTime && a.lastWriteTime != b.lastWriteTime) {
                return ascending ? (a.lastWriteTime < b.lastWriteTime) : (a.lastWriteTime > b.lastWriteTime);
            }
            return naturalLessUtf8(a.filenameUtf8, b.filenameUtf8);
        });
    } else {
        std::sort(entries.begin(), entries.end(), [ascending](const Entry& a, const Entry& b) {
            return ascending
                    ? naturalLessUtf8(a.filenameUtf8, b.filenameUtf8)
                    : naturalLessUtf8(b.filenameUtf8, a.filenameUtf8);
        });
    }
}

FolderSortOrder FolderIndex::sortOrder() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return sortOrder_;
}

bool FolderIndex::sortAscending() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return sortAscending_;
}

void FolderIndex::setSortOrder(
        const FolderSortOrder order,
        const std::optional<std::filesystem::path>& focusFile,
        const std::optional<bool> ascending) {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_) return;
    const bool nextAscending = ascending.has_value()
            ? *ascending
            : (order != sortOrder_ ? defaultSortAscending(order) : sortAscending_);
    if (sortOrder_ == order && sortAscending_ == nextAscending) return;

    std::optional<std::filesystem::path> targetFile;
    if (focusFile.has_value() && !focusFile->empty()) {
        targetFile = *focusFile;
    } else if (!entries_.empty() && currentIndex_ < entries_.size()) {
        targetFile = entries_[currentIndex_].path;
    }

    sortOrder_ = order;
    sortAscending_ = nextAscending;
    sortEntries(directories_, sortOrder_, sortAscending_);
    sortEntries(otherFiles_, sortOrder_, sortAscending_);
    if (entries_.empty()) {
        currentIndex_ = 0;
        return;
    }

    sortEntries(entries_, sortOrder_, sortAscending_);

    size_t activeIndex = 0;
    if (targetFile.has_value()) {
        for (size_t i = 0; i < entries_.size(); i++) {
            if (sameFilename(entries_[i].path, *targetFile)) {
                activeIndex = i;
                break;
            }
        }
    }
    currentIndex_ = activeIndex;
}

void FolderIndex::setCurrentFile(const std::filesystem::path& filePath) {
    const std::filesystem::path normalized = file_utils::resolveFullPathKeepLink(filePath);
    const std::filesystem::path dir = normalizeDirectoryPath(normalized.parent_path());

    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (ready_ && !directory_.empty() && sameDirectory(directory_, dir)) {
            for (size_t idx = 0; idx < entries_.size(); idx++) {
                if (sameFilename(entries_[idx].path, normalized)) {
                    currentIndex_ = idx;
                    return;
                }
            }
        }
    }

    startScan(dir, normalized, /*allowNonStandardFocusImage=*/true);
}

void FolderIndex::setDirectory(const std::filesystem::path& dirPath) {
    const std::filesystem::path dir = normalizeDirectoryPath(dirPath);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (ready_ && !directory_.empty() && sameDirectory(directory_, dir)) {
            currentIndex_ = 0;
            return;
        }
    }
    startScan(dir, std::nullopt, /*allowNonStandardFocusImage=*/false);
}

void FolderIndex::startScan(
        const std::filesystem::path& dir,
        const std::optional<std::filesystem::path>& focusFile,
        const bool allowNonStandardFocusImage) {
    cancelAndJoinWorker();

    FolderSortOrder initialOrder = FolderSortOrder::LastModified;
    bool initialAscending = false;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        directory_ = dir;
        entries_.clear();
        directories_.clear();
        otherFiles_.clear();
        currentIndex_ = 0;
        ready_ = false;
        initialOrder = sortOrder_;
        initialAscending = sortAscending_;
    }

    worker_ = std::thread([this, dir, focusFile, allowNonStandardFocusImage, initialOrder, initialAscending]() {
        try {
        platform::setCurrentThreadLowPriority();
        std::vector<Entry> found;
        std::vector<Entry> foundDirs;
        std::vector<Entry> foundOther;

        std::error_code ec;
        std::filesystem::directory_iterator it(
                dir, std::filesystem::directory_options::skip_permission_denied, ec);
        const std::filesystem::directory_iterator end;

        while (!ec && it != end) {
            if (cancelRequested_.load(std::memory_order_relaxed)) {
                return;
            }
            const std::filesystem::directory_entry& entry = *it;
            const std::filesystem::path entryPath = entry.path();
            std::error_code dirEc;
            if (entry.is_directory(dirEc) && !dirEc) {
                if (!platform::isHiddenDirectory(entryPath)) {
                    std::error_code timeEc;
                    const auto writeTime = entry.last_write_time(timeEc);
                    foundDirs.push_back({entryPath, file_utils::utf8FromPath(entryPath.filename()), writeTime, !timeEc});
                }
            } else {
                std::error_code typeEc;
                if (entry.is_regular_file(typeEc) && !typeEc) {
                    if (isSupportedImageExtension(entryPath)) {
                        std::error_code timeEc;
                        const auto writeTime = entry.last_write_time(timeEc);
                        found.push_back({entryPath, file_utils::utf8FromPath(entryPath.filename()), writeTime, !timeEc});
                    } else if (!platform::isHiddenFile(entryPath)) {
                        std::error_code timeEc;
                        const auto writeTime = entry.last_write_time(timeEc);
                        foundOther.push_back({entryPath, file_utils::utf8FromPath(entryPath.filename()), writeTime, !timeEc});
                    }
                }
            }
            it.increment(ec);
        }

        if (cancelRequested_.load(std::memory_order_relaxed)) {
            return;
        }

        if (allowNonStandardFocusImage && focusFile.has_value() && !focusFile->empty()) {
            // Ensure a directly opened image is present even if its extension was non-standard.
            // Never inject directories or ordinary Explorer-selected non-images into the image list.
            const bool hasCurrent = std::any_of(found.begin(), found.end(), [&](const Entry& item) {
                return sameFilename(item.path, *focusFile);
            });
            if (!hasCurrent) {
                std::error_code typeEc;
                if (std::filesystem::is_regular_file(*focusFile, typeEc) && !typeEc) {
                    std::erase_if(foundOther, [&](const Entry& item) {
                        return sameFilename(item.path, *focusFile);
                    });
                    std::error_code timeEc;
                    const auto writeTime = std::filesystem::last_write_time(*focusFile, timeEc);
                    found.push_back({*focusFile, file_utils::utf8FromPath(focusFile->filename()), writeTime, !timeEc});
                }
            }
        }

        sortEntries(found, initialOrder, initialAscending);
        sortEntries(foundDirs, initialOrder, initialAscending);
        sortEntries(foundOther, initialOrder, initialAscending);

        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (sortOrder_ != initialOrder || sortAscending_ != initialAscending) {
                sortEntries(found, sortOrder_, sortAscending_);
                sortEntries(foundDirs, sortOrder_, sortAscending_);
                sortEntries(foundOther, sortOrder_, sortAscending_);
            }
            size_t activeIndex = 0;
            if (focusFile.has_value()) {
                for (size_t i = 0; i < found.size(); i++) {
                    if (sameFilename(found[i].path, *focusFile)) {
                        activeIndex = i;
                        break;
                    }
                }
            }
            entries_ = std::move(found);
            directories_ = std::move(foundDirs);
            otherFiles_ = std::move(foundOther);
            currentIndex_ = activeIndex;
            ready_ = true;
        }
        readyCv_.notify_all();
        } catch (...) {
            const std::lock_guard<std::mutex> lock(mutex_);
            ready_ = true;
            readyCv_.notify_all();
        }
    });
}

std::optional<std::filesystem::path> FolderIndex::step(const int delta) {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_ || entries_.size() <= 1 || delta == 0) {
        return std::nullopt;
    }
    const auto count = static_cast<std::ptrdiff_t>(entries_.size());
    std::ptrdiff_t next = (static_cast<std::ptrdiff_t>(currentIndex_) + delta) % count;
    if (next < 0) next += count;
    currentIndex_ = static_cast<size_t>(next);
    return entries_[currentIndex_].path;
}

size_t FolderIndex::imageCount() {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    return stopping_ ? 0 : entries_.size();
}

std::vector<std::filesystem::path> FolderIndex::allFiles() {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_) return {};
    std::vector<std::filesystem::path> paths;
    paths.reserve(entries_.size());
    for (const Entry& entry : entries_) {
        paths.push_back(entry.path);
    }
    return paths;
}

std::vector<std::filesystem::path> FolderIndex::allDirectories() {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_) return {};
    std::vector<std::filesystem::path> paths;
    paths.reserve(directories_.size());
    for (const Entry& entry : directories_) {
        paths.push_back(entry.path);
    }
    return paths;
}

std::vector<std::filesystem::path> FolderIndex::allOtherFiles() {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_) return {};
    std::vector<std::filesystem::path> paths;
    paths.reserve(otherFiles_.size());
    for (const Entry& entry : otherFiles_) {
        paths.push_back(entry.path);
    }
    return paths;
}

std::vector<std::filesystem::path> FolderIndex::allNonDirectoryFiles() {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_) return {};
    std::vector<Entry> merged;
    merged.reserve(entries_.size() + otherFiles_.size());
    merged.insert(merged.end(), entries_.begin(), entries_.end());
    merged.insert(merged.end(), otherFiles_.begin(), otherFiles_.end());
    sortEntries(merged, sortOrder_, sortAscending_);
    std::vector<std::filesystem::path> paths;
    paths.reserve(merged.size());
    for (const Entry& entry : merged) {
        paths.push_back(entry.path);
    }
    return paths;
}

size_t FolderIndex::currentIndex() {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_ || entries_.empty()) return 0;
    return currentIndex_;
}

std::optional<std::filesystem::path> FolderIndex::selectIndex(const size_t index) {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_ || index >= entries_.size()) return std::nullopt;
    currentIndex_ = index;
    return entries_[currentIndex_].path;
}

std::filesystem::path FolderIndex::directory() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return directory_;
}

bool FolderIndex::removeFile(const std::filesystem::path& filePath) {
    if (filePath.empty()) return false;
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_ || directory_.empty() ||
        (entries_.empty() && otherFiles_.empty() && directories_.empty())) {
        return false;
    }

    const std::filesystem::path normalized = normalizeDirectoryPath(filePath);
    const std::filesystem::path fileDir = normalizeDirectoryPath(normalized.parent_path());
    if (!sameDirectory(directory_, fileDir)) return false;

    bool removed = false;
    for (size_t i = 0; i < entries_.size(); i++) {
        if (sameFilename(entries_[i].path, normalized)) {
            entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(i));
            if (entries_.empty()) {
                currentIndex_ = 0;
            } else if (i < currentIndex_) {
                currentIndex_--;
            } else if (currentIndex_ >= entries_.size()) {
                currentIndex_ = entries_.size() - 1;
            }
            removed = true;
            break;
        }
    }

    auto eraseFromList = [&](std::vector<Entry>& list) {
        for (size_t i = 0; i < list.size(); i++) {
            if (sameFilename(list[i].path, normalized)) {
                list.erase(list.begin() + static_cast<std::ptrdiff_t>(i));
                removed = true;
                break;
            }
        }
    };
    eraseFromList(otherFiles_);
    eraseFromList(directories_);

    return removed;
}

size_t FolderIndex::removeFiles(const std::vector<std::filesystem::path>& filePaths) {
    if (filePaths.empty()) return 0;
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_ || directory_.empty() ||
        (entries_.empty() && otherFiles_.empty() && directories_.empty())) {
        return 0;
    }

    std::unordered_set<std::string> targets;
    targets.reserve(filePaths.size());
    for (const std::filesystem::path& filePath : filePaths) {
        if (filePath.empty()) continue;
        const std::filesystem::path normalized = normalizeDirectoryPath(filePath);
        const std::filesystem::path fileDir = normalizeDirectoryPath(normalized.parent_path());
        if (!sameDirectory(directory_, fileDir)) continue;
#ifdef _WIN32
        targets.insert(file_utils::asciiLower(file_utils::utf8FromPath(normalized.filename())));
#else
        targets.insert(file_utils::utf8FromPath(normalized.filename()));
#endif
    }
    if (targets.empty()) return 0;

    size_t totalRemoved = 0;

    if (!entries_.empty()) {
        size_t removedBeforeCurrent = 0;
        size_t writePos = 0;
        for (size_t i = 0; i < entries_.size(); i++) {
#ifdef _WIN32
            const std::string key = file_utils::asciiLower(entries_[i].filenameUtf8);
#else
            const std::string& key = entries_[i].filenameUtf8;
#endif
            if (targets.find(key) != targets.end()) {
                if (i < currentIndex_) removedBeforeCurrent++;
                continue;
            }
            if (writePos != i) {
                entries_[writePos] = std::move(entries_[i]);
            }
            writePos++;
        }

        const size_t removed = entries_.size() - writePos;
        if (removed > 0) {
            entries_.resize(writePos);
            if (entries_.empty()) {
                currentIndex_ = 0;
            } else {
                currentIndex_ = (currentIndex_ > removedBeforeCurrent) ? (currentIndex_ - removedBeforeCurrent) : 0;
                if (currentIndex_ >= entries_.size()) {
                    currentIndex_ = entries_.size() - 1;
                }
            }
            totalRemoved += removed;
        }
    }

    auto compactList = [&](std::vector<Entry>& list) -> size_t {
        if (list.empty()) return 0;
        size_t writePos = 0;
        for (size_t i = 0; i < list.size(); i++) {
#ifdef _WIN32
            const std::string key = file_utils::asciiLower(list[i].filenameUtf8);
#else
            const std::string& key = list[i].filenameUtf8;
#endif
            if (targets.find(key) != targets.end()) {
                continue;
            }
            if (writePos != i) {
                list[writePos] = std::move(list[i]);
            }
            writePos++;
        }
        const size_t removed = list.size() - writePos;
        if (removed > 0) {
            list.resize(writePos);
        }
        return removed;
    };

    totalRemoved += compactList(otherFiles_);
    totalRemoved += compactList(directories_);

    return totalRemoved;
}

bool FolderIndex::renameFile(const std::filesystem::path& oldPath, const std::filesystem::path& newPath) {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_ || entries_.empty() || directory_.empty()) return false;

    const std::filesystem::path normOld = file_utils::resolveFullPathKeepLink(oldPath);
    const std::filesystem::path normNew = file_utils::resolveFullPathKeepLink(newPath);
    const std::filesystem::path oldDir = normalizeDirectoryPath(normOld.parent_path());
    if (!sameDirectory(directory_, oldDir)) return false;

    std::optional<std::filesystem::path> focusPath;
    if (currentIndex_ < entries_.size()) {
        focusPath = entries_[currentIndex_].path;
    }

    bool found = false;
    for (size_t i = 0; i < entries_.size(); i++) {
        if (sameFilename(entries_[i].path, normOld)) {
            const bool wasFocused = (i == currentIndex_);
            entries_[i].path = normNew;
            entries_[i].filenameUtf8 = file_utils::utf8FromPath(normNew.filename());
            std::error_code mtimeEc;
            const auto mtime = std::filesystem::last_write_time(normNew, mtimeEc);
            if (!mtimeEc) {
                entries_[i].lastWriteTime = mtime;
                entries_[i].hasWriteTime = true;
            }
            if (wasFocused) focusPath = normNew;
            found = true;
            break;
        }
    }
    if (!found) return false;

    sortEntries(entries_, sortOrder_, sortAscending_);
    if (focusPath.has_value()) {
        for (size_t i = 0; i < entries_.size(); i++) {
            if (sameFilename(entries_[i].path, *focusPath)) {
                currentIndex_ = i;
                break;
            }
        }
    }
    return true;
}

void FolderIndex::refresh(const std::optional<std::filesystem::path>& focusFile) {
    std::filesystem::path dir;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        dir = directory_;
    }
    if (dir.empty()) return;
    startScan(dir, focusFile, /*allowNonStandardFocusImage=*/false);
}

std::vector<std::filesystem::path> FolderIndex::neighborFiles() {
    std::unique_lock<std::mutex> lock(mutex_);
    readyCv_.wait(lock, [this]() { return ready_ || stopping_; });
    if (stopping_ || entries_.size() <= 1) {
        return {};
    }
    const size_t count = entries_.size();
    const size_t nextIdx = (currentIndex_ + 1) % count;
    const size_t prevIdx = (currentIndex_ + count - 1) % count;
    std::vector<std::filesystem::path> result;
    result.push_back(entries_[nextIdx].path);
    if (prevIdx != nextIdx) {
        result.push_back(entries_[prevIdx].path);
    }
    return result;
}
