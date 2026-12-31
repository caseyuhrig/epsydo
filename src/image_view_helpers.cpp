#include "image_view_helpers.h"
#include "file_utils.h"
#include "platform.h"

#include <filament/TextureSampler.h>

#include <algorithm>
#include <cmath>
#include <random>
#include <utility>

// =============================================================================
// HudOverlay
// =============================================================================

void HudOverlay::init(filament::MaterialInstance* matInstance) {
    materialInstance_ = matInstance;
    if (materialInstance_ != nullptr) {
        materialInstance_->setParameter("opacity", 1.0f);
    }
    lastOpacity_ = -1.0f;
}

void HudOverlay::destroy(filament::Engine* engine, filament::Scene* scene) {
    if (engine == nullptr) return;
    mesh_.destroy(engine, scene);
    if (texture_ != nullptr) {
        engine->destroy(texture_);
        texture_ = nullptr;
    }
    if (materialInstance_ != nullptr) {
        engine->destroy(materialInstance_);
        materialInstance_ = nullptr;
    }
    lastRenderedText_.clear();
    lastPillW_ = 0;
    lastVpW_ = 0;
    lastVpH_ = 0;
    lastOpacity_ = -1.0f;
}

void HudOverlay::update(
        filament::Engine* engine,
        filament::Scene* scene,
        const std::string& text,
        const float opacity,
        const int vpW,
        const int vpH) {
    if (materialInstance_ == nullptr || engine == nullptr || scene == nullptr || vpW <= 0 || vpH <= 0) {
        return;
    }
    if (text.empty() || opacity <= 0.005f) {
        mesh_.hide(scene);
        lastRenderedText_.clear();
        lastOpacity_ = -1.0f;
        return;
    }

    if (text != lastRenderedText_ || vpW != lastVpW_ || vpH != lastVpH_) {
        const int pillH = 34;
        const int estW = static_cast<int>(text.size()) * 9 + 36;
        const int maxHi = std::min(760, std::max(80, vpW - 24));
        const int pillW = std::clamp(estW, std::min(120, maxHi), maxHi);

        filament::Texture* oldTex = nullptr;
        if (texture_ == nullptr || text != lastRenderedText_ || pillW != lastPillW_) {
            std::vector<uint8_t> rgba(static_cast<size_t>(pillW) * static_cast<size_t>(pillH) * 4u, 0);
            const float radius = 10.0f;
            for (int y = 0; y < pillH; y++) {
                for (int x = 0; x < pillW; x++) {
                    const float px = static_cast<float>(x) + 0.5f;
                    const float py = static_cast<float>(y) + 0.5f;
                    const float rx = std::max(0.0f, std::abs(px - static_cast<float>(pillW) * 0.5f) - (static_cast<float>(pillW) * 0.5f - radius));
                    const float ry = std::max(0.0f, std::abs(py - static_cast<float>(pillH) * 0.5f) - (static_cast<float>(pillH) * 0.5f - radius));
                    const float dist = std::sqrt(rx * rx + ry * ry) - radius;
                    if (dist >= 0.75f) continue;
                    const float cov = std::clamp(0.75f - dist, 0.0f, 1.0f);
                    const bool isBorder = (dist > -1.35f);
                    const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(pillW) + static_cast<size_t>(x)) * 4u;
                    rgba[o + 0] = isBorder ? 86 : 16;
                    rgba[o + 1] = isBorder ? 92 : 18;
                    rgba[o + 2] = isBorder ? 104 : 22;
                    rgba[o + 3] = static_cast<uint8_t>(std::lround((isBorder ? 235.0f : 212.0f) * cov));
                }
            }
            platform::drawCenteredTextOnRgba(
                    rgba.data(), pillW, pillH,
                    12, 0, pillW - 12, pillH,
                    text, 15, false, 240, 244, 248, false);

            oldTex = texture_;
            texture_ = filament::Texture::Builder()
                    .width(static_cast<uint32_t>(pillW))
                    .height(static_cast<uint32_t>(pillH))
                    .levels(1)
                    .sampler(filament::Texture::Sampler::SAMPLER_2D)
                    .format(filament::Texture::InternalFormat::RGBA8)
                    .build(*engine);
            texture_->setImage(*engine, 0,
                    pixelBufferFromVector(std::move(rgba),
                            filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));

            filament::TextureSampler sampler(
                    filament::TextureSampler::MinFilter::LINEAR,
                    filament::TextureSampler::MagFilter::LINEAR,
                    filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
            materialInstance_->setParameter("overlay", texture_, sampler);
            lastPillW_ = pillW;
        }

        const float marginBottom = 16.0f;
        const float x0 = (static_cast<float>(vpW) - static_cast<float>(pillW)) * 0.5f;
        const float x1 = x0 + static_cast<float>(pillW);
        const float y1 = static_cast<float>(vpH) - marginBottom;
        const float y0 = std::max(4.0f, y1 - static_cast<float>(pillH));

        const float ndcX0 = (x0 / static_cast<float>(vpW)) * 2.0f - 1.0f;
        const float ndcX1 = (x1 / static_cast<float>(vpW)) * 2.0f - 1.0f;
        const float ndcY0 = 1.0f - (y0 / static_cast<float>(vpH)) * 2.0f;
        const float ndcY1 = 1.0f - (y1 / static_cast<float>(vpH)) * 2.0f;

        std::vector<QuadVertex> verts = {
                {ndcX0, ndcY0, 0.0f, 0.0f, 0.0f},
                {ndcX1, ndcY0, 0.0f, 1.0f, 0.0f},
                {ndcX1, ndcY1, 0.0f, 1.0f, 1.0f},
                {ndcX0, ndcY1, 0.0f, 0.0f, 1.0f},
        };
        std::vector<uint16_t> idxs = {0, 1, 2, 0, 2, 3};

        mesh_.upload(engine, scene, materialInstance_,
                std::move(verts), std::move(idxs),
                configureQuadVertex,
                /*priority=*/7, /*cull=*/false,
                /*minVertexCapacity=*/4, /*minIndexCapacity=*/6);
        if (oldTex != nullptr) {
            engine->flushAndWait();
            engine->destroy(oldTex);
        }
        lastRenderedText_ = text;
        lastVpW_ = vpW;
        lastVpH_ = vpH;
    }

    if (std::abs(opacity - lastOpacity_) > 0.005f) {
        materialInstance_->setParameter("opacity", opacity);
        lastOpacity_ = opacity;
    }
}

// =============================================================================
// AnimationPlayer
// =============================================================================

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

// =============================================================================
// SlideshowController
// =============================================================================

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
    if (shuffle_) {
        std::random_device rd;
        std::mt19937 rng(rd());
        std::shuffle(order_.begin(), order_.end(), rng);
        for (size_t i = 0; i < order_.size(); i++) {
            if (pathsEqual(order_[i], currentFile)) {
                std::swap(order_[0], order_[i]);
                break;
            }
        }
    } else {
        for (size_t i = 0; i < order_.size(); i++) {
            if (pathsEqual(order_[i], currentFile)) {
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
