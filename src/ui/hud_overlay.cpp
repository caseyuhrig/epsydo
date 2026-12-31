#include "ui/hud_overlay.hpp"
#include "platform/platform.hpp"

#include <filament/TextureSampler.h>

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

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
