#pragma once

#include <utils/Entity.h>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace filament {
class Engine;
class IndexBuffer;
class Material;
class MaterialInstance;
class Scene;
class Texture;
class VertexBuffer;
}  // namespace filament

// Encapsulates a single textured quad in a Filament Scene (MaterialInstance,
// unit quad VertexBuffer/IndexBuffer, active 2D Texture, transformable Entity).
struct FilamentImageQuad {
    filament::MaterialInstance* materialInstance = nullptr;
    filament::VertexBuffer* vertexBuffer = nullptr;
    filament::IndexBuffer* indexBuffer = nullptr;
    filament::Texture* texture = nullptr;
    utils::Entity entity;
    bool inScene = false;

    void init(filament::Engine* engine, filament::Material* imageMaterial, float clearLinear);
    void setBackgroundColor(float r, float g, float b);

    void setTransform(
            filament::Engine* engine,
            int vpW, int vpH,
            int imgW, int imgH,
            double zoomLevel,
            double panPxX, double panPxY,
            int rotationQuad,
            bool flipH, bool flipV);

    // Uploads a caller-owned RGBA buffer (taking ownership via releaseFn(userData)) as the active
    // texture and returns the previous texture so the caller can destroy it after presenting.
    filament::Texture* uploadOwnedRgba(
            filament::Engine* engine,
            int width, int height,
            bool generateMipmaps,
            const uint8_t* pixels,
            size_t byteSize,
            void (*releaseFn)(void*),
            void* userData,
            bool flushAfterUpload);

    // Uploads an RGBA byte vector as the active texture and returns the previous texture.
    filament::Texture* uploadRgba(
            filament::Engine* engine,
            int width, int height,
            bool generateMipmaps,
            std::vector<uint8_t>&& rgba,
            bool flushAfterUpload);

    // Replaces level-0 pixels of the existing texture in place (for animation frames).
    void updateFrameRgba(filament::Engine* engine, std::vector<uint8_t>&& rgba);

    static void destroyTexture(filament::Engine* engine, filament::Texture* tex);

    void show(filament::Scene* scene);
    void hide(filament::Scene* scene);
    void destroy(filament::Engine* engine, filament::Scene* scene);
};
