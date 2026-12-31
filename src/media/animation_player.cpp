#include "media/animation_player.hpp"
#include "ui/filament_helpers.hpp"

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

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

bool AnimationPlayer::uploadFrame(
        const size_t frameIdx, filament::Engine* engine, filament::Texture* imageTexture) {
    if (!animation_.has_value() || imageTexture == nullptr || engine == nullptr) return false;
    if (frameIdx >= animation_->frames.size()) return false;
    const AnimationFrame& frame = animation_->frames[frameIdx];
    if (frame.rgba.empty()) return false;

    imageTexture->setImage(*engine, 0,
            pixelBufferFromVector(std::vector<uint8_t>(frame.rgba),
                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    frameIndex_ = frameIdx;
    return true;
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

bool AnimationPlayer::stepFrame(
        const int delta, filament::Engine* engine, filament::Texture* imageTexture) {
    if (delta == 0 || !isAnimated()) return false;
    paused_ = true;
    const auto count = static_cast<std::ptrdiff_t>(animation_->frames.size());
    std::ptrdiff_t next = (static_cast<std::ptrdiff_t>(frameIndex_) + delta) % count;
    if (next < 0) next += count;
    return uploadFrame(static_cast<size_t>(next), engine, imageTexture);
}

bool AnimationPlayer::advanceIfDue(filament::Engine* engine, filament::Texture* imageTexture) {
    if (paused_ || !isAnimated()) return false;
    const auto now = std::chrono::steady_clock::now();
    if (now < nextFrameTime_) return false;
    const size_t nextIdx = (frameIndex_ + 1) % animation_->frames.size();
    const bool uploaded = uploadFrame(nextIdx, engine, imageTexture);
    const int delayMs = std::clamp(animation_->frames[nextIdx].delayMs, 16, 10000);
    nextFrameTime_ = now + std::chrono::milliseconds(delayMs);
    return uploaded;
}
