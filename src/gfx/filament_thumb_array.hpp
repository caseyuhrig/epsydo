#pragma once

#include "gfx/filament_helpers.hpp"

#include <cstdint>
#include <vector>

namespace filament {
class Engine;
class Material;
class MaterialInstance;
class Scene;
class Texture;
}  // namespace filament

struct ThumbVertex {
    float x, y, z;
    float r, g, b, a;
    float u, v;
    float layer, textured;
};

// Encapsulates the GPU SAMPLER_2D_ARRAY texture, MaterialInstance, and batched
// dynamic mesh used to render the thumbnail grid in a single draw call.
struct FilamentThumbArray {
    filament::MaterialInstance* materialInstance = nullptr;
    filament::Texture* arrayTexture = nullptr;
    DynamicRenderableMesh<ThumbVertex, uint32_t> mesh;

    bool hasTexture() const { return arrayTexture != nullptr; }
    bool hasMaterial() const { return materialInstance != nullptr; }

    // Lazily allocates the 2D array texture and MaterialInstance (returning true if newly allocated).
    bool ensureAllocated(
            filament::Engine* engine,
            filament::Material* thumbMaterial,
            uint32_t dim,
            uint32_t layers,
            uint8_t mipLevels,
            float clearLinear);

    void setBackgroundColor(float r, float g, float b);

    void uploadMipRegion(
            filament::Engine* engine,
            uint8_t level,
            uint32_t xOff, uint32_t yOff,
            uint32_t layer,
            uint32_t width, uint32_t height,
            std::vector<uint8_t>&& rgba);

    void uploadMesh(
            filament::Engine* engine,
            filament::Scene* scene,
            std::vector<ThumbVertex> vertices,
            std::vector<uint32_t> indices,
            bool addToScene);

    // Zero-copy swap of the GPU array texture from `src` into `this` (used by tab tear-off & docking).
    bool transferTextureFrom(
            FilamentThumbArray& src,
            filament::Scene* srcScene,
            filament::Material* thumbMaterial,
            float clearLinear);

    void show(filament::Scene* scene);
    void hide(filament::Scene* scene);
    void destroy(filament::Engine* engine, filament::Scene* scene);
};
