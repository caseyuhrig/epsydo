#pragma once

#include "app_types.hpp"
#include "filament_helpers.hpp"

#include <filament/Engine.h>
#include <filament/MaterialInstance.h>
#include <filament/Scene.h>
#include <filament/Texture.h>

#include <cstdint>
#include <string>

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
