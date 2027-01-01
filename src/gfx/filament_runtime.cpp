#include "gfx/filament_runtime.hpp"

#include "core/logging.hpp"
#include "gfx/filament_helpers.hpp"

#include <filament/Engine.h>
#include <filament/Material.h>
#include <filament/Texture.h>
#include <utils/Panic.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <utility>

namespace {

void onFilamentPanic(void*, const utils::Panic& panic) {
    app_log::reportFatalException(panic.what(), "Filament Panic");
    std::_Exit(1);
}

constexpr uint8_t UI_MATERIAL[] = {
#include "ui_material.inc"
};

// Lightweight bilinear RGBA resampler for small UI icon bitmaps (keeps src/gfx/ independent of src/media/).
std::vector<uint8_t> resizeIconRgba(
        const uint8_t* src, const int srcW, const int srcH,
        const int dstW, const int dstH) {
    std::vector<uint8_t> dst(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u, 0);
    if (src == nullptr || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return dst;

    const float scaleX = static_cast<float>(srcW) / static_cast<float>(dstW);
    const float scaleY = static_cast<float>(srcH) / static_cast<float>(dstH);
    for (int y = 0; y < dstH; y++) {
        const float sy = (static_cast<float>(y) + 0.5f) * scaleY - 0.5f;
        const int y0 = std::clamp(static_cast<int>(std::floor(sy)), 0, srcH - 1);
        const int y1 = std::clamp(y0 + 1, 0, srcH - 1);
        const float fy = std::clamp(sy - static_cast<float>(y0), 0.0f, 1.0f);
        for (int x = 0; x < dstW; x++) {
            const float sx = (static_cast<float>(x) + 0.5f) * scaleX - 0.5f;
            const int x0 = std::clamp(static_cast<int>(std::floor(sx)), 0, srcW - 1);
            const int x1 = std::clamp(x0 + 1, 0, srcW - 1);
            const float fx = std::clamp(sx - static_cast<float>(x0), 0.0f, 1.0f);

            const size_t i00 = (static_cast<size_t>(y0) * static_cast<size_t>(srcW) + static_cast<size_t>(x0)) * 4u;
            const size_t i10 = (static_cast<size_t>(y0) * static_cast<size_t>(srcW) + static_cast<size_t>(x1)) * 4u;
            const size_t i01 = (static_cast<size_t>(y1) * static_cast<size_t>(srcW) + static_cast<size_t>(x0)) * 4u;
            const size_t i11 = (static_cast<size_t>(y1) * static_cast<size_t>(srcW) + static_cast<size_t>(x1)) * 4u;
            const size_t out = (static_cast<size_t>(y) * static_cast<size_t>(dstW) + static_cast<size_t>(x)) * 4u;

            for (size_t c = 0; c < 4u; c++) {
                const float top = static_cast<float>(src[i00 + c]) * (1.0f - fx) +
                                  static_cast<float>(src[i10 + c]) * fx;
                const float bot = static_cast<float>(src[i01 + c]) * (1.0f - fx) +
                                  static_cast<float>(src[i11 + c]) * fx;
                const float val = top * (1.0f - fy) + bot * fy;
                dst[out + c] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(val)), 0, 255));
            }
        }
    }
    return dst;
}

}  // namespace

FilamentRuntime::~FilamentRuntime() {
    destroy();
}

void FilamentRuntime::installPanicHandler() {
    utils::Panic::setPanicHandler(onFilamentPanic, nullptr);
}

void FilamentRuntime::init() {
    if (engine != nullptr) return;
    engine = filament::Engine::Builder()
            .backend(filament::Engine::Backend::VULKAN)
            .build();
    if (engine == nullptr) {
        throw std::runtime_error("Filament Vulkan engine could not be started");
    }
    app_log::logInfo("Filament Vulkan engine initialized");

    uiMaterial = createMaterial(UI_MATERIAL, sizeof(UI_MATERIAL));
}

filament::Material* FilamentRuntime::createMaterial(const uint8_t* packageData, const size_t packageSize) {
    if (engine == nullptr || packageData == nullptr || packageSize == 0) return nullptr;
    return filament::Material::Builder()
            .package(packageData, packageSize)
            .build(*engine);
}

void FilamentRuntime::destroyMaterial(filament::Material*& material) {
    if (engine != nullptr && material != nullptr) {
        engine->destroy(material);
    }
    material = nullptr;
}

void FilamentRuntime::flush() const {
    if (engine != nullptr) engine->flush();
}

void FilamentRuntime::flushAndWait() const {
    if (engine != nullptr) engine->flushAndWait();
}

void FilamentRuntime::ensureUiInitialized(const float dpi) {
    if (engine == nullptr) return;
    if (iconArrayTexture == nullptr) {
        iconArrayTexture = filament::Texture::Builder()
                .width(UI_ICON_TEX_DIM)
                .height(UI_ICON_TEX_DIM)
                .depth(UI_ICON_SLOTS)
                .levels(1)
                .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
                .format(filament::Texture::InternalFormat::RGBA8)
                .build(*engine);
        iconArrayTexture->setImage(*engine, 0, 0, 0, 0, UI_ICON_TEX_DIM, UI_ICON_TEX_DIM, 1,
                pixelBufferFromVector(
                        std::vector<uint8_t>(static_cast<size_t>(UI_ICON_TEX_DIM) * UI_ICON_TEX_DIM * 4u, 0),
                        filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    }
    (void)getOrCreateFont(dpi);
    engine->flush();
}

FilamentRuntime::DpiFontEntry& FilamentRuntime::getOrCreateFont(const float dpi) {
    const int dpiKey = quantizeDpi(dpi);
    auto [it, inserted] = fontsByDpi_.try_emplace(dpiKey);
    DpiFontEntry& entry = it->second;
    if (inserted || !entry.atlas.isValid()) {
        entry.dpi = static_cast<float>(dpiKey) / 100.0f;
        entry.uploadedGen = 0;
        entry.atlas.build(
                platform::defaultUiFontPath(),
                entry.dpi,
                platform::defaultUiIconFontPath(),
                platform::defaultUiFallbackFontPaths(),
                platform::defaultUiBoldFontPath());
    }
    syncFontTexture(entry);
    return entry;
}

const FilamentRuntime::DpiFontEntry* FilamentRuntime::findFont(const int dpiKey) const {
    const auto it = fontsByDpi_.find(dpiKey);
    return (it != fontsByDpi_.end()) ? &it->second : nullptr;
}

void FilamentRuntime::syncFontTexture(DpiFontEntry& entry) {
    if (engine == nullptr || !entry.atlas.isValid()) return;
    const uint64_t gen = entry.atlas.atlasGeneration();
    const uint32_t w = static_cast<uint32_t>(entry.atlas.atlasWidth());
    const uint32_t h = static_cast<uint32_t>(entry.atlas.atlasHeight());
    if (w == 0 || h == 0 || entry.atlas.atlasR8().empty()) return;
    if (entry.texture != nullptr && entry.uploadedGen == gen &&
        entry.textureWidth == w && entry.textureHeight == h) {
        return;
    }

    if (entry.texture == nullptr || entry.textureWidth != w || entry.textureHeight != h) {
        if (entry.texture != nullptr) {
            // Retire without stalling the GPU; destroyed in FilamentRuntime::destroy().
            retiredFontTextures_.push_back(entry.texture);
        }
        entry.texture = filament::Texture::Builder()
                .width(w)
                .height(h)
                .levels(1)
                .sampler(filament::Texture::Sampler::SAMPLER_2D)
                .format(filament::Texture::InternalFormat::R8)
                .build(*engine);
        entry.textureWidth = w;
        entry.textureHeight = h;
    }

    entry.texture->setImage(*engine, 0,
            pixelBufferFromVector(std::vector<uint8_t>(entry.atlas.atlasR8()),
                    filament::Texture::Format::R, filament::Texture::Type::UBYTE));
    entry.uploadedGen = gen;
}

int FilamentRuntime::findIconLayer(const std::string& key) const {
    const auto it = iconKeyToLayer_.find(key);
    return (it != iconKeyToLayer_.end()) ? it->second : -1;
}

void FilamentRuntime::aliasIconKey(const std::string& key, const int layer) {
    if (key.empty()) return;
    iconKeyToLayer_[key] = layer;
}

int FilamentRuntime::uploadIconRgba(const std::string& key, const platform::RgbaBitmap& bmp) {
    if (iconArrayTexture == nullptr || engine == nullptr) return -1;
    if (bmp.width <= 0 || bmp.height <= 0 || bmp.rgba.empty()) return -1;
    if (const auto it = iconKeyToLayer_.find(key); it != iconKeyToLayer_.end()) {
        return it->second;
    }
    if (nextIconLayer_ >= static_cast<int>(UI_ICON_SLOTS)) {
        return -1;
    }
    std::vector<uint8_t> sized;
    if (bmp.width == UI_ICON_TEX_DIM && bmp.height == UI_ICON_TEX_DIM) {
        sized = bmp.rgba;
    } else {
        sized = resizeIconRgba(bmp.rgba.data(), bmp.width, bmp.height, UI_ICON_TEX_DIM, UI_ICON_TEX_DIM);
    }
    if (sized.size() != static_cast<size_t>(UI_ICON_TEX_DIM) * static_cast<size_t>(UI_ICON_TEX_DIM) * 4u) {
        return -1;
    }

    const int layer = nextIconLayer_++;
    iconArrayTexture->setImage(*engine, 0,
            0, 0, static_cast<uint32_t>(layer),
            static_cast<uint32_t>(UI_ICON_TEX_DIM),
            static_cast<uint32_t>(UI_ICON_TEX_DIM),
            1,
            pixelBufferFromVector(std::move(sized),
                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    iconKeyToLayer_[key] = layer;
    return layer;
}

void FilamentRuntime::destroy() {
    if (engine == nullptr) return;
    engine->flushAndWait();
    for (auto& [dpiKey, entry] : fontsByDpi_) {
        if (entry.texture != nullptr) {
            engine->destroy(entry.texture);
            entry.texture = nullptr;
        }
    }
    fontsByDpi_.clear();
    for (filament::Texture* tex : retiredFontTextures_) {
        if (tex != nullptr) {
            engine->destroy(tex);
        }
    }
    retiredFontTextures_.clear();
    if (iconArrayTexture != nullptr) {
        engine->destroy(iconArrayTexture);
        iconArrayTexture = nullptr;
    }
    iconKeyToLayer_.clear();
    nextIconLayer_ = 0;
    if (uiMaterial != nullptr) {
        engine->destroy(uiMaterial);
        uiMaterial = nullptr;
    }
    filament::Engine::destroy(&engine);
    engine = nullptr;
}
