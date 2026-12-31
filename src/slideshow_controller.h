#pragma once

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <vector>

// Timed sequential / shuffled slideshow controller for Image View.
class SlideshowController {
public:
    bool isActive() const { return active_; }
    int intervalMs() const { return intervalMs_; }
    bool isShuffled() const { return shuffle_; }

    void setIntervalMs(int ms);
    void setShuffle(bool shuffle);
    bool toggleShuffle();
    void start(const std::vector<std::filesystem::path>& files, const std::filesystem::path& currentFile);
    void stop();
    void resetTimer();
    void rebuildOrder(const std::vector<std::filesystem::path>& files, const std::filesystem::path& currentFile);

    // Returns true if the slideshow timer elapsed and resets the next tick deadline.
    bool consumeDueTick();
    // Advances to the next candidate path in shuffled mode, rebuilding/reshuffling on wrap.
    std::optional<std::filesystem::path> nextShuffledPath(
            const std::vector<std::filesystem::path>& latestFiles,
            const std::filesystem::path& currentFile);
    size_t orderSize() const { return order_.size(); }

private:
    bool active_ = false;
    int intervalMs_ = 4000;
    bool shuffle_ = false;
    std::chrono::steady_clock::time_point nextTime_{};
    std::vector<std::filesystem::path> order_;
    size_t pos_ = 0;
};
