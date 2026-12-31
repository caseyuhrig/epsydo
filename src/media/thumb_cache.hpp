#pragma once

#include "media/thumb_generator.hpp"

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

// Multi-threaded SIMD-accelerated thumbnail loader and disk cache.
// Uses a fast worker pool plus a dedicated heavy-file worker lane (large PDFs, uncached videos,
// huge files) backed by ThumbGenerator so slow/large items never starve fast thumbnails.
class ThumbCache {
public:
    static constexpr int MAX_THUMB_DIM = ThumbGenerator::MAX_THUMB_DIM;
    static constexpr uint8_t THUMB_MIP_LEVELS = ThumbGenerator::THUMB_MIP_LEVELS;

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

    // Controls whether video/folder media art prefers vertical movie posters over 16:9 widescreen cards.
    void setUseMoviePosters(bool usePosters);

    // Controls whether cached online movie/TV artwork is used for video thumbnails and folder collages.
    void setOnlineMediaArt(bool enabled);

    // Replaces the pending work queue with prioritized file indices (visible cells first).
    void setPriorityQueue(uint64_t folderGeneration, const std::vector<size_t>& indices);

    // Drains up to maxCount completed thumbnails for GPU upload (non-blocking).
    size_t pollCompleted(std::vector<CompletedThumb>& out, size_t maxCount);

    // Returns true if worker threads still have pending or in-flight thumbnails (fast or heavy).
    bool hasPendingWork() const;

    // Returns true if fast-lane workers still have pending, in-flight, or ready-to-upload thumbnails
    // (excludes heavy-lane jobs so initial window presentation never stalls waiting on big PDFs/audio/video).
    bool hasFastPendingWork() const;

    // Computes ~/.epsydo/thumbs/<path>/<filename>.thumb512.png for a resolved source path.
    static std::filesystem::path cachePathFor(const std::filesystem::path& sourcePath);

private:
    bool isCancelled(uint64_t folderGeneration, uint64_t workToken) const;
    void ensureHeavyWorkersStartedLocked();
    void workerLoop();
    void heavyWorkerLoop();
    void runAndPublishJob(
            uint64_t jobGen, uint64_t jobToken, size_t jobIndex, const std::filesystem::path& jobPath, bool isFastWorker);

    ThumbGenerator generator_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::condition_variable heavyCv_;
    bool running_ = false;
    bool stopping_ = false;
    std::atomic<bool> stoppingAtomic_{false};
    std::atomic<uint64_t> activeGen_{0};
    std::atomic<uint64_t> workToken_{0};
    std::atomic<uint32_t> backdropRgb_{0x00171717u};
    std::atomic<bool> useMoviePosters_{false};
    std::atomic<bool> onlineMediaArt_{true};

    uint64_t folderGeneration_ = 0;
    std::vector<std::filesystem::path> files_;
    std::deque<size_t> pending_;
    std::deque<size_t> heavyPending_;
    std::unordered_set<size_t> heavyPendingSet_;
    std::unordered_map<size_t, uint64_t> inFlight_;
    size_t fastInFlightCount_ = 0;
    std::unordered_set<size_t> completedIndices_;
    std::deque<CompletedThumb> completed_;
    std::vector<std::thread> workers_;
    std::vector<std::thread> heavyWorkers_;
};
