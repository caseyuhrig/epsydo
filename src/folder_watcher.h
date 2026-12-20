#pragma once

#include <chrono>
#include <filesystem>
#include <memory>

// Monitors a single directory on a background thread using Win32 ReadDirectoryChangesW
// and signals debounced changes when supported image files are added, removed, renamed, or modified.
class FolderWatcher {
public:
    FolderWatcher();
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
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
