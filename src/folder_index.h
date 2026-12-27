#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

// Pure C++ STL background folder indexer for image navigation.
// Scans directory entries off the UI thread so opening an image never stalls,
// and sorts files by Last Modified (newest first) or Name (portable natural order).
enum class FolderSortOrder {
    LastModified,
    Name,
};

class FolderIndex {
public:
    FolderIndex() = default;
    ~FolderIndex();

    FolderIndex(const FolderIndex&) = delete;
    FolderIndex& operator=(const FolderIndex&) = delete;

    // Sets the active image file. Starts an asynchronous scan if its directory changed.
    void setCurrentFile(const std::filesystem::path& filePath);

    // Scans a directory directly (selecting the first image once indexed).
    void setDirectory(const std::filesystem::path& dirPath);

    // Returns the active sort order (defaults to LastModified).
    FolderSortOrder sortOrder() const;

    // Updates the sort order and re-sorts the indexed files in place, keeping focusFile
    // (or the current image if focusFile is omitted) selected.
    void setSortOrder(FolderSortOrder order, const std::optional<std::filesystem::path>& focusFile = std::nullopt);

    // Advances the active index by delta (e.g. +1 next, -1 previous) with wrap-around.
    // Waits only if a background scan for the active directory is still in progress.
    // Returns std::nullopt when no other image is available in the folder.
    std::optional<std::filesystem::path> step(int delta);

    // Total indexed images in the current folder (waits if scan is still running).
    size_t imageCount();

    // Snapshot of all indexed images in the active sort order (waits if scan is still running).
    std::vector<std::filesystem::path> allFiles();

    // Snapshot of visible subdirectories in the active sort order (waits if scan is still running).
    std::vector<std::filesystem::path> allDirectories();

    // Snapshot of visible non-image files in the active sort order (waits if scan is still running).
    std::vector<std::filesystem::path> allOtherFiles();

    // Current selected index in the folder (waits if scan is still running).
    size_t currentIndex();

    // Sets the active index directly and returns that file path if in bounds.
    std::optional<std::filesystem::path> selectIndex(size_t index);

    // Returns up to two adjacent images (next, then previous) for background prefetching.
    // Returns empty if stopped or if the folder has fewer than 2 images.
    std::vector<std::filesystem::path> neighborFiles();

    // Returns the currently indexed directory path.
    std::filesystem::path directory() const;

    // Removes a file from the active folder index (e.g. after moving it out), adjusting
    // currentIndex_ cleanly. Returns true if the file was present and removed.
    bool removeFile(const std::filesystem::path& filePath);

    // Removes a batch of files in a single O(N) pass. Returns the number of entries removed.
    size_t removeFiles(const std::vector<std::filesystem::path>& filePaths);

    // Updates a renamed file in place (re-sorting cleanly and keeping it focused if selected).
    bool renameFile(const std::filesystem::path& oldPath, const std::filesystem::path& newPath);

    // Re-scans the active directory on a background thread (e.g. after files moved in).
    void refresh(const std::optional<std::filesystem::path>& focusFile = std::nullopt);

    // Returns true once the current directory scan has finished (non-blocking).
    bool isReady() const;

    // Waits up to `maxWait` for the current scan. Returns whether it has finished.
    bool waitUntilReady(std::chrono::milliseconds maxWait);

    // "Modified" times of the indexed files, by path (waits if scan is still running).
    using WriteTimes = std::unordered_map<std::filesystem::path::string_type, std::filesystem::file_time_type>;
    WriteTimes writeTimes();

    // Signals any running scan to cancel and wakes waiters without joining yet.
    void requestStop();

    // Wakes any waiters and stops background scanning cleanly before shutdown.
    void stop();

    // Checks whether the filename has a supported image extension (forwards to file_utils::isImagePath).
    static bool isSupportedImageExtension(const std::filesystem::path& filePath);

private:
    struct Entry {
        std::filesystem::path path;
        std::string filenameUtf8;
        std::filesystem::file_time_type lastWriteTime{};
        bool hasWriteTime = false;
    };

    // A canceled scan can hang for a while in a slow or offline folder. It is left to finish by itself, so
    // opening another folder never waits for it.
    struct Scan {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> cancelled = std::make_shared<std::atomic<bool>>(false);
        std::shared_ptr<std::atomic<bool>> finished = std::make_shared<std::atomic<bool>>(false);
    };

    void cancelScans();
    void runScan(const std::filesystem::path& dir, const std::optional<std::filesystem::path>& focusFile,
            FolderSortOrder initialOrder, const std::atomic<bool>& cancelled);
    void startScan(const std::filesystem::path& dir, const std::optional<std::filesystem::path>& focusFile);
    static void sortEntries(std::vector<Entry>& entries, FolderSortOrder order);

    mutable std::mutex mutex_;
    std::condition_variable readyCv_;
    std::filesystem::path directory_;
    std::vector<Entry> entries_;
    std::vector<Entry> directories_;
    std::vector<Entry> otherFiles_;
    FolderSortOrder sortOrder_ = FolderSortOrder::LastModified;
    size_t currentIndex_ = 0;
    bool ready_ = true;
    bool stopping_ = false;

    std::vector<Scan> scans_;  // The last one is current.
};
