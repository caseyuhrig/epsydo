#pragma once

#include "platform/platform.hpp"
#include "ui/ui_font.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace filament {
class Engine;
class Material;
class Texture;
}  // namespace filament

// UI shell icon atlas dimensions (<= 255 layers to stay within 8-bit layer limits).
// 24x24 matches small tab/sidebar icon sizing (1:1 at 150% DPI).
constexpr uint32_t UI_ICON_SLOTS = 255;
constexpr int UI_ICON_TEX_DIM = 24;

// Reusable process-wide Filament/Vulkan graphics runtime shared across all windows.
// Owns the Filament Vulkan Engine, shared UI shader material, per-DPI Cobbletext
// font atlas GPU textures, and a generic 24x24 RGBA SAMPLER_2D_ARRAY icon atlas.
class FilamentRuntime {
public:
    struct DpiFontEntry {
        UiFontAtlas atlas;
        filament::Texture* texture = nullptr;
        uint32_t textureWidth = 0;
        uint32_t textureHeight = 0;
        uint64_t uploadedGen = 0;
        float dpi = 1.0f;
    };

    FilamentRuntime() = default;
    ~FilamentRuntime();
    FilamentRuntime(const FilamentRuntime&) = delete;
    FilamentRuntime& operator=(const FilamentRuntime&) = delete;

    filament::Engine* engine = nullptr;
    filament::Material* uiMaterial = nullptr;
    filament::Texture* iconArrayTexture = nullptr;

    static int quantizeDpi(const float dpi) {
        return static_cast<int>(std::lround(std::clamp(dpi, 0.5f, 4.0f) * 100.0f));
    }

    // Installs the process-wide Filament panic handler (routes to app_log fatal report).
    static void installPanicHandler();

    // Initializes the Filament Vulkan engine and shared UI material.
    void init();

    // Builds or destroys an application-owned Filament material package on `engine`.
    filament::Material* createMaterial(const uint8_t* packageData, size_t packageSize);
    void destroyMaterial(filament::Material*& material);
    void flush() const;
    void flushAndWait() const;

    // Lazily initializes the shared icon atlas texture and pre-warms the font atlas for dpi.
    void ensureUiInitialized(float dpi);

    // Per-DPI Cobbletext font atlas & GPU texture cache.
    DpiFontEntry& getOrCreateFont(float dpi);
    const DpiFontEntry* findFont(int dpiKey) const;
    void syncFontTexture(DpiFontEntry& entry);

    // Generic 24x24 RGBA icon atlas cache.
    int findIconLayer(const std::string& key) const;
    void aliasIconKey(const std::string& key, int layer);
    int uploadIconRgba(const std::string& key, const platform::RgbaBitmap& bmp);

    // Destroys all owned GPU resources and shuts down the Filament engine.
    // Callers owning additional Filament resources on `engine` must destroy them first.
    void destroy();

private:
    std::unordered_map<int, DpiFontEntry> fontsByDpi_;
    std::vector<filament::Texture*> retiredFontTextures_;
    std::unordered_map<std::string, int> iconKeyToLayer_;
    int nextIconLayer_ = 0;
};
