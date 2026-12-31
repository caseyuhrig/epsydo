#include "media/slideshow_controller.hpp"
#include "core/favorites.hpp"

#include <algorithm>
#include <random>

void SlideshowController::setIntervalMs(const int ms) {
    intervalMs_ = std::clamp(ms, 500, 60000);
    if (active_) {
        resetTimer();
    }
}

void SlideshowController::setShuffle(const bool shuffle) {
    shuffle_ = shuffle;
}

bool SlideshowController::toggleShuffle() {
    shuffle_ = !shuffle_;
    return shuffle_;
}

void SlideshowController::start(
        const std::vector<std::filesystem::path>& files,
        const std::filesystem::path& currentFile) {
    active_ = true;
    rebuildOrder(files, currentFile);
    resetTimer();
}

void SlideshowController::stop() {
    if (!active_) return;
    active_ = false;
    order_.clear();
    pos_ = 0;
}

void SlideshowController::resetTimer() {
    nextTime_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(intervalMs_);
}

void SlideshowController::rebuildOrder(
        const std::vector<std::filesystem::path>& files,
        const std::filesystem::path& currentFile) {
    order_ = files;
    pos_ = 0;
    if (order_.size() <= 1) return;
    const std::string curKey = currentFile.empty() ? std::string{} : FavoritesStore::normalizeKey(currentFile);
    if (shuffle_) {
        std::random_device rd;
        std::mt19937 rng(rd());
        std::shuffle(order_.begin(), order_.end(), rng);
        if (!curKey.empty()) {
            for (size_t i = 0; i < order_.size(); i++) {
                if (!order_[i].empty() && FavoritesStore::normalizeKey(order_[i]) == curKey) {
                    std::swap(order_[0], order_[i]);
                    break;
                }
            }
        }
    } else if (!curKey.empty()) {
        for (size_t i = 0; i < order_.size(); i++) {
            if (!order_[i].empty() && FavoritesStore::normalizeKey(order_[i]) == curKey) {
                pos_ = i;
                break;
            }
        }
    }
}

bool SlideshowController::consumeDueTick() {
    if (!active_) return false;
    const auto now = std::chrono::steady_clock::now();
    if (now < nextTime_) return false;
    nextTime_ = now + std::chrono::milliseconds(intervalMs_);
    return true;
}

std::optional<std::filesystem::path> SlideshowController::nextShuffledPath(
        const std::vector<std::filesystem::path>& latestFiles,
        const std::filesystem::path& currentFile) {
    if (order_.size() <= 1) {
        rebuildOrder(latestFiles, currentFile);
        if (order_.size() <= 1) {
            stop();
            return std::nullopt;
        }
    }
    pos_++;
    if (pos_ >= order_.size()) {
        rebuildOrder(latestFiles, currentFile);
        pos_ = (order_.size() > 1) ? 1 : 0;
    }
    if (pos_ >= order_.size()) return std::nullopt;
    return order_[pos_];
}
