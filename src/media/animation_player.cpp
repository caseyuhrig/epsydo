#include "media/animation_player.hpp"

#include <algorithm>
#include <utility>

void AnimationPlayer::setAnimation(std::optional<LoadedAnimation> anim) {
    animation_ = std::move(anim);
    frameIndex_ = 0;
    paused_ = false;
    if (isAnimated()) {
        const int delayMs = std::clamp(animation_->frames[0].delayMs, 16, 10000);
        nextFrameTime_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
    }
}

void AnimationPlayer::clear() {
    animation_.reset();
    frameIndex_ = 0;
    paused_ = false;
}

const AnimationFrame* AnimationPlayer::frameAt(const size_t frameIdx) {
    if (!animation_.has_value() || frameIdx >= animation_->frames.size()) return nullptr;
    const AnimationFrame& frame = animation_->frames[frameIdx];
    if (frame.rgba.empty()) return nullptr;
    frameIndex_ = frameIdx;
    return &frame;
}

bool AnimationPlayer::togglePause() {
    if (!isAnimated()) return false;
    paused_ = !paused_;
    if (!paused_) {
        const int delayMs = std::clamp(animation_->frames[frameIndex_].delayMs, 16, 10000);
        nextFrameTime_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
    }
    return true;
}

const AnimationFrame* AnimationPlayer::stepFrame(const int delta) {
    if (delta == 0 || !isAnimated()) return nullptr;
    paused_ = true;
    const auto count = static_cast<std::ptrdiff_t>(animation_->frames.size());
    std::ptrdiff_t next = (static_cast<std::ptrdiff_t>(frameIndex_) + delta) % count;
    if (next < 0) next += count;
    return frameAt(static_cast<size_t>(next));
}

const AnimationFrame* AnimationPlayer::advanceIfDue() {
    if (paused_ || !isAnimated()) return nullptr;
    const auto now = std::chrono::steady_clock::now();
    if (now < nextFrameTime_) return nullptr;
    const size_t nextIdx = (frameIndex_ + 1) % animation_->frames.size();
    const AnimationFrame* frame = frameAt(nextIdx);
    const int delayMs = std::clamp(animation_->frames[nextIdx].delayMs, 16, 10000);
    nextFrameTime_ = now + std::chrono::milliseconds(delayMs);
    return frame;
}
