#pragma once

#include "media/image_io.hpp"

#include <chrono>
#include <cstddef>
#include <optional>

// Pure media playback timer & frame selector for animated GIF and WebP images.
class AnimationPlayer {
public:
    void setAnimation(std::optional<LoadedAnimation> anim);
    void clear();

    bool isAnimated() const { return animation_.has_value() && animation_->isAnimated(); }
    bool isPaused() const { return paused_; }
    size_t frameCount() const { return animation_.has_value() ? animation_->frames.size() : 0; }
    std::chrono::steady_clock::time_point nextFrameTime() const { return nextFrameTime_; }

    bool togglePause();
    const AnimationFrame* stepFrame(int delta);
    const AnimationFrame* advanceIfDue();

private:
    const AnimationFrame* frameAt(size_t frameIdx);

    std::optional<LoadedAnimation> animation_;
    size_t frameIndex_ = 0;
    bool paused_ = false;
    std::chrono::steady_clock::time_point nextFrameTime_{};
};
