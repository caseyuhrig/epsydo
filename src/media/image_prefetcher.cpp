#include "media/image_prefetcher.hpp"

#include "core/folder_index.hpp"
#include "core/logging.hpp"
#include "platform/platform.hpp"

#include <algorithm>
#include <exception>
#include <string>
#include <utility>

ImagePrefetcher::~ImagePrefetcher() {
    stop();
}

void ImagePrefetcher::start(FolderIndex& folderIndex) {
    folderIndex_ = &folderIndex;
    worker_ = std::thread([this]() {
        try {
            runLoop();
        } catch (const std::exception& e) {
            app_log::logError(std::string("ImagePrefetcher exception: ") + e.what());
        } catch (...) {
            app_log::logError("ImagePrefetcher unknown exception");
        }
    });
}

void ImagePrefetcher::requestNeighbors() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        generation_++;
    }
    cv_.notify_one();
}

void ImagePrefetcher::invalidateAll() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        cache_.clear();
        generation_++;
    }
    cv_.notify_one();
}

std::optional<LoadedImage> ImagePrefetcher::take(const std::filesystem::path& path) {
    const file_utils::FileStamp currentStamp = file_utils::readFileStamp(path);
    const std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = cache_.begin(); it != cache_.end(); ++it) {
        if (it->path == path) {
            const bool fresh = !it->stamp.valid || !currentStamp.valid || it->stamp == currentStamp;
            LoadedImage image = std::move(it->image);
            cache_.erase(it);
            if (!fresh) {
                return std::nullopt;
            }
            return image;
        }
    }
    return std::nullopt;
}

void ImagePrefetcher::requestStop() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        generation_++;
    }
    cv_.notify_all();
}

void ImagePrefetcher::stop() {
    requestStop();
    if (worker_.joinable()) {
        worker_.join();
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    cache_.clear();
}

void ImagePrefetcher::runLoop() {
    platform::setCurrentThreadLowPriority();
    uint64_t seenGeneration = 0;
    for (;;) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this, seenGeneration]() {
                return stopping_ || generation_ != seenGeneration;
            });
            if (stopping_) return;
            seenGeneration = generation_;
        }

        if (folderIndex_ == nullptr) continue;
        const std::vector<std::filesystem::path> targets = folderIndex_->neighborFiles();

        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_) return;
            if (generation_ != seenGeneration) continue;
            for (auto it = cache_.begin(); it != cache_.end();) {
                const bool keep = std::find(targets.begin(), targets.end(), it->path) != targets.end();
                if (!keep) {
                    it = cache_.erase(it);
                } else {
                    ++it;
                }
            }
        }

        for (const std::filesystem::path& target : targets) {
            const file_utils::FileStamp targetStamp = file_utils::readFileStamp(target);
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_) return;
                if (generation_ != seenGeneration) break;
                bool alreadyFresh = false;
                for (auto it = cache_.begin(); it != cache_.end(); ) {
                    if (it->path == target) {
                        if (it->stamp.valid && targetStamp.valid && it->stamp == targetStamp) {
                            alreadyFresh = true;
                            ++it;
                        } else {
                            it = cache_.erase(it);
                        }
                    } else {
                        ++it;
                    }
                }
                if (alreadyFresh) continue;
            }

            LoadedImage decoded = decodeImageFile(target, /*decodeAnimation=*/true);
            if (decoded.pixels == nullptr) continue;

            const std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || generation_ != seenGeneration) {
                if (stopping_) return;
                break;
            }
            cache_.push_back({target, targetStamp, std::move(decoded)});
        }
    }
}
