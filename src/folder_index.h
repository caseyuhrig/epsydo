#pragma once

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

// Pure C++ STL background folder indexer for image navigation.
// Scans directory entries off the UI thread so opening an image never stalls,
// and sorts filenames using a portable natural-order comparator.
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

    // Advances the active index by delta (e.g. +1 next, -1 previous) with wrap-around.
    // Waits only if a background scan for the active directory is still in progress.
    // Returns std::nullopt when no other image is available in the folder.
    std::optional<std::filesystem::path> step(int delta);

    // Total indexed images in the current folder (waits if scan is still running).
    size_t imageCount();

    // Snapshot of all indexed images in natural order (waits if scan is still running).
    std::vector<std::filesystem::path> allFiles();

    // Current selected index in the folder (waits if scan is still running).
    size_t currentIndex();

    // Sets the active index directly and returns that file path if in bounds.
    std::optional<std::filesystem::path> selectIndex(size_t index);

    // Returns up to two adjacent images (next, then previous) for background prefetching.
    // Returns empty if stopped or if the folder has fewer than 2 images.
    std::vector<std::filesystem::path> neighborFiles();

    // Wakes any waiters and stops background scanning cleanly before shutdown.
    void stop();

    // Checks whether the filename has a supported stb_image extension.
    static bool isSupportedImageExtension(const std::filesystem::path& filePath);

private:
    void cancelAndJoinWorker();
    void startScan(const std::filesystem::path& dir, const std::optional<std::filesystem::path>& focusFile);

    std::mutex mutex_;
    std::condition_variable readyCv_;
    std::filesystem::path directory_;
    std::vector<std::filesystem::path> files_;
    size_t currentIndex_ = 0;
    bool ready_ = true;
    bool stopping_ = false;

    std::atomic<bool> cancelRequested_{false};
    std::thread worker_;
};
