#pragma once

#include "media/media_decode.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

struct ExplorerWindow;

// Self-contained controller for Explorer hover-to-play video (silent) and audio (waveOut + FFT) previews.
class HoverPreviewPlayer {
public:
    bool isPending() const { return pending_; }
    bool isActive() const { return active_; }
    bool isBusy() const { return pending_ || active_; }
    bool isAudio() const { return isAudio_; }
    bool hasFrameFor(const size_t fileIndex) const {
        return active_ && hasFrame_ && fileIndex == fileIndex_ && frameW_ > 0 && frameH_ > 0;
    }
    int frameWidth() const { return frameW_; }
    int frameHeight() const { return frameH_; }

    bool adjustAudioVolume(float vol01);

    // Stops any pending or active preview. Returns true if a visible preview frame was cleared.
    bool stop();
    void updateTarget(ExplorerWindow& app, int hitIndex);
    void tick(ExplorerWindow& app);

private:
    std::unique_ptr<media::MediaPreviewStream> stream_;
    std::vector<uint8_t> frameScratch_;
    bool pending_ = false;
    bool active_ = false;
    bool hasFrame_ = false;
    bool isAudio_ = false;
    size_t fileIndex_ = SIZE_MAX;
    std::filesystem::path path_;
    std::chrono::steady_clock::time_point hoverStartTime_{};
    int frameW_ = 0;
    int frameH_ = 0;
};
