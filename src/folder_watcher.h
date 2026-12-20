#pragma once

#include <atomic>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <thread>

// Monitors a single directory on a background thread using Win32 ReadDirectoryChangesW
// and signals debounced changes when supported image files are added, removed, renamed, or modified.
class FolderWatcher {
public:
    FolderWatcher() = default;
    ~FolderWatcher();

    FolderWatcher(const FolderWatcher&) = delete;
    FolderWatcher& operator=(const FolderWatcher&) = delete;

    // Starts watching dirPath (restarting only if the directory changed).
    void watch(const std::filesystem::path& dirPath);

    // Signals the watcher thread to exit without blocking on join().
    void requestStop();

    // Stops watching and joins the background thread cleanly.
    void stop();

    // Clears any pending change notification (e.g., right after an internal batch move/delete).
    void clearPending();

    // Returns true once the debounce interval has elapsed since the last detected image change.
    bool consumeDebouncedChange(std::chrono::milliseconds debounce = std::chrono::milliseconds(250));

private:
    void runLoop(std::filesystem::path dir);

    std::mutex mutex_;
    std::filesystem::path watchedDir_;
    void* stopEvent_ = nullptr;
    void* dirHandle_ = nullptr;
    std::thread worker_;

    std::atomic<bool> running_{false};
    std::atomic<bool> pendingChange_{false};
    std::atomic<int64_t> lastEventSteadyMs_{0};
};
