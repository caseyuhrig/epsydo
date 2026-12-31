#pragma once

#include "app_types.h"
#include "filament_helpers.h"
#include "image_io.h"

#include <filament/Engine.h>
#include <filament/MaterialInstance.h>
#include <filament/Scene.h>
#include <filament/Texture.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// Pinned/transient bottom HUD status pill overlay backed by a single RGBA8 Filament texture.
class HudOverlay {
public:
    void init(filament::MaterialInstance* matInstance);
    void destroy(filament::Engine* engine, filament::Scene* scene);

    bool isPinned() const { return pinned_; }
    void setPinned(const bool pinned) { pinned_ = pinned; }
    bool togglePinned() {
        pinned_ = !pinned_;
        return pinned_;
    }

    void update(
            filament::Engine* engine,
            filament::Scene* scene,
            const std::string& text,
            float opacity,
            int vpW,
            int vpH);

private:
    filament::MaterialInstance* materialInstance_ = nullptr;
    filament::Texture* texture_ = nullptr;
    DynamicRenderableMesh<QuadVertex, uint16_t> mesh_;
    bool pinned_ = false;
    std::string lastRenderedText_;
    int lastPillW_ = 0;
    int lastVpW_ = 0;
    int lastVpH_ = 0;
    float lastOpacity_ = -1.0f;
};

// Playback controller for animated GIF and WebP images.
class AnimationPlayer {
public:
    void setAnimation(std::optional<LoadedAnimation> anim);
    void clear();

    bool isAnimated() const { return animation_.has_value() && animation_->isAnimated(); }
    bool isPaused() const { return paused_; }
    size_t frameCount() const { return animation_.has_value() ? animation_->frames.size() : 0; }
    std::chrono::steady_clock::time_point nextFrameTime() const { return nextFrameTime_; }

    bool togglePause();
    bool stepFrame(int delta, filament::Engine* engine, filament::Texture* imageTexture);
    bool advanceIfDue(filament::Engine* engine, filament::Texture* imageTexture);

private:
    bool uploadFrame(size_t frameIdx, filament::Engine* engine, filament::Texture* imageTexture);

    std::optional<LoadedAnimation> animation_;
    size_t frameIndex_ = 0;
    bool paused_ = false;
    std::chrono::steady_clock::time_point nextFrameTime_{};
};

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
