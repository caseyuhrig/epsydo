#include "media/thumb_cache.hpp"

#include "platform/platform.hpp"

#include <algorithm>
#include <utility>

ThumbCache::~ThumbCache() {
    stop();
}

void ThumbCache::start() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (running_) return;
    running_ = true;
    stopping_ = false;
    stoppingAtomic_.store(false, std::memory_order_release);
    const unsigned int hw = std::thread::hardware_concurrency();
    // Fast worker lane (2-4 threads) handles cached thumbs, images, folders, and normal icons.
    // Heavy workers are spawned lazily on first heavy job to keep app startup instant.
    const unsigned int fastThreadCount = std::clamp(hw > 3 ? hw / 2 : 2u, 2u, 4u);

    workers_.reserve(fastThreadCount);
    for (unsigned int i = 0; i < fastThreadCount; i++) {
        workers_.emplace_back([this]() { workerLoop(); });
    }
}

void ThumbCache::ensureHeavyWorkersStartedLocked() {
    if (!heavyWorkers_.empty() || !running_ || stopping_) return;
    const unsigned int hw = std::thread::hardware_concurrency();
    const unsigned int heavyThreadCount = (hw >= 4) ? 2u : 1u;
    heavyWorkers_.reserve(heavyThreadCount);
    for (unsigned int i = 0; i < heavyThreadCount; i++) {
        heavyWorkers_.emplace_back([this]() { heavyWorkerLoop(); });
    }
}

void ThumbCache::requestStop() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) return;
        stopping_ = true;
        stoppingAtomic_.store(true, std::memory_order_release);
        workToken_.fetch_add(1, std::memory_order_acq_rel);
        pending_.clear();
        heavyPending_.clear();
        heavyPendingSet_.clear();
        completed_.clear();
        completedIndices_.clear();
        inFlight_.clear();
    }
    cv_.notify_all();
    heavyCv_.notify_all();
}

void ThumbCache::stop() {
    requestStop();
    for (std::thread& worker : workers_) {
        if (worker.joinable()) worker.join();
    }
    workers_.clear();
    for (std::thread& worker : heavyWorkers_) {
        if (worker.joinable()) worker.join();
    }
    heavyWorkers_.clear();
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_.clear();
    heavyPending_.clear();
    heavyPendingSet_.clear();
    completed_.clear();
    completedIndices_.clear();
    inFlight_.clear();
    fastInFlightCount_ = 0;
    files_.clear();
    running_ = false;
    stopping_ = false;
    stoppingAtomic_.store(false, std::memory_order_release);
}

void ThumbCache::setFolder(const uint64_t folderGeneration, std::vector<std::filesystem::path> files) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        folderGeneration_ = folderGeneration;
        activeGen_.store(folderGeneration, std::memory_order_release);
        workToken_.fetch_add(1, std::memory_order_acq_rel);
        files_ = std::move(files);
        pending_.clear();
        heavyPending_.clear();
        heavyPendingSet_.clear();
        inFlight_.clear();
        completedIndices_.clear();
        completed_.clear();
    }
    cv_.notify_all();
    heavyCv_.notify_all();
}

void ThumbCache::clearPending() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        workToken_.fetch_add(1, std::memory_order_acq_rel);
        pending_.clear();
        heavyPending_.clear();
        heavyPendingSet_.clear();
        inFlight_.clear();
        completedIndices_.clear();
        completed_.clear();
    }
    cv_.notify_all();
    heavyCv_.notify_all();
}

void ThumbCache::setBackdropRgb(const uint8_t r, const uint8_t g, const uint8_t b) {
    const uint32_t packed = (static_cast<uint32_t>(r) << 16) |
                            (static_cast<uint32_t>(g) << 8) |
                            static_cast<uint32_t>(b);
    backdropRgb_.store(packed, std::memory_order_relaxed);
}

void ThumbCache::setUseMoviePosters(const bool usePosters) {
    useMoviePosters_.store(usePosters, std::memory_order_relaxed);
}

void ThumbCache::setOnlineMediaArt(const bool enabled) {
    onlineMediaArt_.store(enabled, std::memory_order_relaxed);
}

void ThumbCache::setPriorityQueue(const uint64_t folderGeneration, const std::vector<size_t>& indices) {
    bool hasHeavy = false;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (folderGeneration != folderGeneration_) return;

        std::unordered_set<size_t> prevHeavy = std::move(heavyPendingSet_);
        pending_.clear();
        heavyPending_.clear();
        heavyPendingSet_.clear();

        for (const size_t idx : indices) {
            if (idx >= files_.size() ||
                inFlight_.find(idx) != inFlight_.end() ||
                completedIndices_.find(idx) != completedIndices_.end()) {
                continue;
            }
            if (prevHeavy.find(idx) != prevHeavy.end()) {
                if (heavyPendingSet_.insert(idx).second) {
                    heavyPending_.push_back(idx);
                }
            } else {
                pending_.push_back(idx);
            }
        }
        hasHeavy = !heavyPending_.empty();
    }
    cv_.notify_all();
    if (hasHeavy) {
        heavyCv_.notify_all();
    }
}

size_t ThumbCache::pollCompleted(std::vector<CompletedThumb>& out, const size_t maxCount) {
    const std::lock_guard<std::mutex> lock(mutex_);
    size_t count = 0;
    while (count < maxCount && !completed_.empty()) {
        completedIndices_.erase(completed_.front().fileIndex);
        out.push_back(std::move(completed_.front()));
        completed_.pop_front();
        count++;
    }
    return count;
}

bool ThumbCache::hasPendingWork() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !pending_.empty() || !heavyPending_.empty() || !inFlight_.empty() || !completed_.empty();
}

bool ThumbCache::hasFastPendingWork() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !pending_.empty() || fastInFlightCount_ > 0 || !completed_.empty();
}

std::vector<ThumbMipLevel> ThumbCache::buildMipChain(
        const uint8_t* rgba, const int width, const int height, const bool opaqueEdgeClamp) {
    return ThumbGenerator::buildMipChain(rgba, width, height, opaqueEdgeClamp);
}

std::filesystem::path ThumbCache::cachePathFor(const std::filesystem::path& sourcePath) {
    return ThumbGenerator::cachePathFor(sourcePath);
}

bool ThumbCache::isCancelled(const uint64_t folderGeneration, const uint64_t workToken) const {
    return stoppingAtomic_.load(std::memory_order_acquire) ||
           activeGen_.load(std::memory_order_acquire) != folderGeneration ||
           workToken_.load(std::memory_order_acquire) != workToken;
}

void ThumbCache::runAndPublishJob(
        const uint64_t jobGen,
        const uint64_t jobToken,
        const size_t jobIndex,
        const std::filesystem::path& jobPath,
        const bool isFastWorker) {
    const uint32_t bgPacked = backdropRgb_.load(std::memory_order_relaxed);
    const uint8_t bgR = static_cast<uint8_t>((bgPacked >> 16) & 0xFFu);
    const uint8_t bgG = static_cast<uint8_t>((bgPacked >> 8) & 0xFFu);
    const uint8_t bgB = static_cast<uint8_t>(bgPacked & 0xFFu);

    CompletedThumb done;
    try {
        done = generator_.generate(
                jobGen,
                jobIndex,
                jobPath,
                bgR,
                bgG,
                bgB,
                [this, jobGen, jobToken]() { return isCancelled(jobGen, jobToken); },
                useMoviePosters_.load(std::memory_order_relaxed),
                onlineMediaArt_.load(std::memory_order_relaxed));
    } catch (...) {
        done = {};
        done.folderGeneration = jobGen;
        done.fileIndex = jobIndex;
        done.failed = true;
    }

    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (isFastWorker && fastInFlightCount_ > 0) {
            fastInFlightCount_--;
        }
        if (const auto it = inFlight_.find(jobIndex); it != inFlight_.end() && it->second == jobToken) {
            inFlight_.erase(it);
        }
        if (!stopping_ &&
            jobGen == folderGeneration_ &&
            jobToken == workToken_.load(std::memory_order_acquire) &&
            (done.failed || !done.mips.empty())) {
            completedIndices_.insert(jobIndex);
            completed_.push_back(std::move(done));
        }
    }
}

void ThumbCache::workerLoop() {
    platform::setCurrentThreadLowPriority();
    for (;;) {
        uint64_t jobGen = 0;
        uint64_t jobToken = 0;
        size_t jobIndex = 0;
        std::filesystem::path jobPath;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return stopping_ || !pending_.empty(); });
            if (stopping_) return;

            jobGen = folderGeneration_;
            jobToken = workToken_.load(std::memory_order_acquire);
            jobIndex = pending_.front();
            pending_.pop_front();
            if (jobIndex >= files_.size()) continue;
            if (!inFlight_.emplace(jobIndex, jobToken).second) continue;
            fastInFlightCount_++;
            jobPath = files_[jobIndex];
        }

        // Offload heavy files (large PDFs > 20 MB, uncached videos/audio, huge images/files) to the
        // dedicated heavy worker lane so fast workers keep flowing through the rest of the folder.
        if (ThumbGenerator::isHeavyJob(jobPath)) {
            bool queuedHeavy = false;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (fastInFlightCount_ > 0) {
                    fastInFlightCount_--;
                }
                if (const auto it = inFlight_.find(jobIndex); it != inFlight_.end() && it->second == jobToken) {
                    inFlight_.erase(it);
                }
                if (!stopping_ &&
                    jobGen == folderGeneration_ &&
                    jobToken == workToken_.load(std::memory_order_acquire)) {
                    if (heavyPendingSet_.insert(jobIndex).second) {
                        heavyPending_.push_back(jobIndex);
                        ensureHeavyWorkersStartedLocked();
                        queuedHeavy = true;
                    }
                }
            }
            if (queuedHeavy) {
                heavyCv_.notify_one();
            }
            continue;
        }

        runAndPublishJob(jobGen, jobToken, jobIndex, jobPath, /*isFastWorker=*/true);
    }
}

void ThumbCache::heavyWorkerLoop() {
    platform::setCurrentThreadLowPriority();
    for (;;) {
        uint64_t jobGen = 0;
        uint64_t jobToken = 0;
        size_t jobIndex = 0;
        std::filesystem::path jobPath;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            heavyCv_.wait(lock, [this]() { return stopping_ || !heavyPending_.empty(); });
            if (stopping_) return;

            jobGen = folderGeneration_;
            jobToken = workToken_.load(std::memory_order_acquire);
            jobIndex = heavyPending_.front();
            heavyPending_.pop_front();
            heavyPendingSet_.erase(jobIndex);
            if (jobIndex >= files_.size()) continue;
            if (!inFlight_.emplace(jobIndex, jobToken).second) continue;
            jobPath = files_[jobIndex];
        }

        runAndPublishJob(jobGen, jobToken, jobIndex, jobPath, /*isFastWorker=*/false);
    }
}
