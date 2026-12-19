#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct ThumbMipLevel {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
};

struct CompletedThumb {
    uint64_t folderGeneration = 0;
    size_t fileIndex = 0;
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
    std::vector<ThumbMipLevel> mips;
    bool bottomIsLight = false;
    bool isFullFrameThumb = false;
    uint16_t colorMask = 0;
    bool failed = false;
};

// Multi-threaded SIMD-accelerated thumbnail loader and disk cache.
// Stores generated PNG thumbnails under ~/.epsydo/thumbs/<path>/<filename>.thumb512.png.
class ThumbCache {
public:
    static constexpr int MAX_THUMB_DIM = 512;
    static constexpr uint8_t THUMB_MIP_LEVELS = 4;  // 512, 256, 128, 64

    // Builds an edge-padded sRGB-correct mipmap chain (THUMB_MIP_LEVELS levels) safe for
    // sub-rect SAMPLER_2D_ARRAY uploads with LINEAR_MIPMAP_LINEAR filtering.
    static std::vector<ThumbMipLevel> buildMipChain(
            const uint8_t* rgba, int width, int height, bool opaqueEdgeClamp);

    ThumbCache() = default;
    ~ThumbCache();

    ThumbCache(const ThumbCache&) = delete;
    ThumbCache& operator=(const ThumbCache&) = delete;

    void start();
    // Signals worker threads to cancel queued/in-flight work without blocking on join().
    void requestStop();
    void stop();

    // Resets the active folder list and discards pending/completed work from prior folders.
    void setFolder(uint64_t folderGeneration, std::vector<std::filesystem::path> files);

    // Cancels pending/buffered thumbnail work for the active folder (e.g. when leaving Thumbnail View).
    void clearPending();

    // Sets the grid backdrop sRGB color used when computing bottom-strip contrast for transparent icons.
    void setBackdropRgb(uint8_t r, uint8_t g, uint8_t b);

    // Replaces the pending work queue with prioritized file indices (visible cells first).
    void setPriorityQueue(uint64_t folderGeneration, const std::vector<size_t>& indices);

    // Drains up to maxCount completed thumbnails for GPU upload (non-blocking).
    size_t pollCompleted(std::vector<CompletedThumb>& out, size_t maxCount);

    // Returns true if worker threads still have pending or in-flight thumbnails.
    bool hasPendingWork() const;

    // Computes ~/.epsydo/thumbs/<path>/<filename>.thumb512.png for a resolved source path.
    static std::filesystem::path cachePathFor(const std::filesystem::path& sourcePath);

private:
    bool isCancelled(uint64_t folderGeneration, uint64_t workToken) const;
    void workerLoop();
    CompletedThumb loadOrGenerate(
            uint64_t folderGeneration, uint64_t workToken, size_t fileIndex,
            const std::filesystem::path& sourcePath) const;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool running_ = false;
    bool stopping_ = false;
    std::atomic<bool> stoppingAtomic_{false};
    std::atomic<uint64_t> activeGen_{0};
    std::atomic<uint64_t> workToken_{0};
    std::atomic<uint32_t> backdropRgb_{0x00171717u};

    uint64_t folderGeneration_ = 0;
    std::vector<std::filesystem::path> files_;
    std::deque<size_t> pending_;
    std::unordered_map<size_t, uint64_t> inFlight_;
    std::unordered_set<size_t> completedIndices_;
    std::deque<CompletedThumb> completed_;
    std::vector<std::thread> workers_;
};
