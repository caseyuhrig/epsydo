#pragma once

#include "core/file_utils.hpp"
#include "media/image_io.hpp"

#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

class FolderIndex;

// Portable C++20 background prefetcher that keeps the immediate neighbor images (next/prev) decoded in memory
// so arrow-key switching skips CPU decompression latency.
class ImagePrefetcher {
public:
    ImagePrefetcher() = default;
    ~ImagePrefetcher();

    ImagePrefetcher(const ImagePrefetcher&) = delete;
    ImagePrefetcher& operator=(const ImagePrefetcher&) = delete;

    void start(FolderIndex& folderIndex);
    void requestNeighbors();
    void invalidateAll();
    std::optional<LoadedImage> take(const std::filesystem::path& path);
    void requestStop();
    void stop();

private:
    struct CachedEntry {
        std::filesystem::path path;
        file_utils::FileStamp stamp;
        LoadedImage image;
    };

    void runLoop();

    FolderIndex* folderIndex_ = nullptr;
    std::mutex mutex_;
    std::condition_variable cv_;
    uint64_t generation_ = 0;
    bool stopping_ = false;
    std::vector<CachedEntry> cache_;
    std::thread worker_;
};
