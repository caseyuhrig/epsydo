#include "gfx/filament_image_quad.hpp"

#include "gfx/filament_helpers.hpp"

#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/RenderableManager.h>
#include <filament/Scene.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>
#include <filament/TransformManager.h>
#include <filament/VertexBuffer.h>
#include <math/mat4.h>
#include <math/vec3.h>
#include <utils/EntityManager.h>

#include <algorithm>
#include <utility>

using filament::math::float3;
using filament::math::mat4f;

void FilamentImageQuad::init(filament::Engine* engine, filament::Material* imageMaterial, const float clearLinear) {
    if (engine == nullptr || imageMaterial == nullptr) return;

    materialInstance = imageMaterial->createInstance();
    materialInstance->setParameter("background", float3{clearLinear, clearLinear, clearLinear});

    std::vector<QuadVertex> vertices = {
            {-1.0f,  1.0f, 0.0f, 0.0f, 0.0f},
            { 1.0f,  1.0f, 0.0f, 1.0f, 0.0f},
            { 1.0f, -1.0f, 0.0f, 1.0f, 1.0f},
            {-1.0f, -1.0f, 0.0f, 0.0f, 1.0f},
            { 0.0f,  0.0f, 0.0f, 0.0f, 0.0f},
    };
    std::vector<uint16_t> indices = {0, 1, 2, 0, 2, 3};

    filament::VertexBuffer::Builder quadVbBuilder;
    quadVbBuilder.vertexCount(static_cast<uint32_t>(vertices.size())).bufferCount(1);
    configureQuadVertex(quadVbBuilder);
    vertexBuffer = quadVbBuilder.build(*engine);
    vertexBuffer->setBufferAt(*engine, 0, bufferDescriptorFromVector(std::move(vertices)));

    indexBuffer = filament::IndexBuffer::Builder()
            .indexCount(static_cast<uint32_t>(indices.size()))
            .bufferType(filament::IndexBuffer::IndexType::USHORT)
            .build(*engine);
    indexBuffer->setBuffer(*engine, bufferDescriptorFromVector(std::move(indices)));

    entity = utils::EntityManager::get().create();
    filament::RenderableManager::Builder(1)
            .boundingBox(DynamicRenderableMesh<QuadVertex, uint16_t>::defaultUnitBounds())
            .material(0, materialInstance)
            .geometry(0, filament::RenderableManager::PrimitiveType::TRIANGLES, vertexBuffer, indexBuffer, 0, 6)
            .culling(false)
            .receiveShadows(false)
            .castShadows(false)
            .build(*engine, entity);
    engine->getTransformManager().create(entity);
}

void FilamentImageQuad::setBackgroundColor(const float r, const float g, const float b) {
    if (materialInstance != nullptr) {
        materialInstance->setParameter("background", float3{r, g, b});
    }
}

void FilamentImageQuad::setTransform(
        filament::Engine* engine,
        const int vpW, const int vpH,
        const int imgW, const int imgH,
        const double zoomLevel,
        const double panPxX, const double panPxY,
        const int rotationQuad,
        const bool flipH, const bool flipV) {
    if (!inScene || engine == nullptr || !entity || imgW <= 0 || imgH <= 0 || vpW <= 0 || vpH <= 0) return;

    const int effW = (rotationQuad % 2 != 0) ? imgH : imgW;
    const int effH = (rotationQuad % 2 != 0) ? imgW : imgH;
    const double fitScale = std::min(
            static_cast<double>(vpW) / static_cast<double>(effW),
            static_cast<double>(vpH) / static_cast<double>(effH));
    const float halfW = static_cast<float>(0.5 * static_cast<double>(imgW) * fitScale);
    const float halfH = static_cast<float>(0.5 * static_cast<double>(imgH) * fitScale);

    constexpr float HALF_PI = 1.5707963267948966f;
    const float rotAngle = -static_cast<float>(rotationQuad) * HALF_PI;
    const float flipX = flipH ? -1.0f : 1.0f;
    const float flipY = flipV ? -1.0f : 1.0f;
    const float z = static_cast<float>(zoomLevel);

    const mat4f toNdc = mat4f::scaling(float3{2.0f / static_cast<float>(vpW), 2.0f / static_cast<float>(vpH), 1.0f});
    const mat4f panM = mat4f::translation(float3{static_cast<float>(panPxX), static_cast<float>(-panPxY), 0.0f});
    const mat4f zoomM = mat4f::scaling(float3{z, z, 1.0f});
    const mat4f rotM = mat4f::rotation(rotAngle, float3{0.0f, 0.0f, 1.0f});
    const mat4f flipM = mat4f::scaling(float3{flipX, flipY, 1.0f});
    const mat4f sizeM = mat4f::scaling(float3{halfW, halfH, 1.0f});

    auto& transforms = engine->getTransformManager();
    const auto instance = transforms.getInstance(entity);
    transforms.setTransform(instance, toNdc * panM * zoomM * rotM * flipM * sizeM);
}

filament::Texture* FilamentImageQuad::uploadOwnedRgba(
        filament::Engine* engine,
        const int width, const int height,
        const bool generateMipmaps,
        const uint8_t* pixels,
        const size_t byteSize,
        void (*releaseFn)(void*),
        void* userData,
        const bool flushAfterUpload) {
    if (engine == nullptr || materialInstance == nullptr || width <= 0 || height <= 0) {
        if (releaseFn != nullptr) releaseFn(userData);
        return nullptr;
    }

    const uint32_t levels = generateMipmaps ? mipLevelsFor(width, height) : 1u;
    filament::Texture* newTexture = filament::Texture::Builder()
            .width(static_cast<uint32_t>(width))
            .height(static_cast<uint32_t>(height))
            .levels(levels)
            .sampler(filament::Texture::Sampler::SAMPLER_2D)
            .format(filament::Texture::InternalFormat::SRGB8_A8)
            .usage(levels > 1
                    ? (filament::Texture::Usage::DEFAULT | filament::Texture::Usage::GEN_MIPMAPPABLE)
                    : filament::Texture::Usage::DEFAULT)
            .build(*engine);

    struct CallbackBox {
        void (*fn)(void*);
        void* user;
    };
    auto* box = new CallbackBox{releaseFn, userData};
    filament::Texture::PixelBufferDescriptor buffer(
            pixels,
            byteSize,
            filament::Texture::Format::RGBA,
            filament::Texture::Type::UBYTE,
            [](void*, size_t, void* u) {
                auto* b = static_cast<CallbackBox*>(u);
                if (b->fn != nullptr) b->fn(b->user);
                delete b;
            },
            box);

    newTexture->setImage(*engine, 0, std::move(buffer));
    if (levels > 1) {
        newTexture->generateMipmaps(*engine);
    }
    if (flushAfterUpload) {
        engine->flushAndWait();
    }

    filament::TextureSampler sampler(
            levels > 1 ? filament::TextureSampler::MinFilter::LINEAR_MIPMAP_LINEAR
                       : filament::TextureSampler::MinFilter::LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
    materialInstance->setParameter("picture", newTexture, sampler);

    filament::Texture* previous = texture;
    texture = newTexture;
    return previous;
}

filament::Texture* FilamentImageQuad::uploadRgba(
        filament::Engine* engine,
        const int width, const int height,
        const bool generateMipmaps,
        std::vector<uint8_t>&& rgba,
        const bool flushAfterUpload) {
    auto* kept = new std::vector<uint8_t>(std::move(rgba));
    return uploadOwnedRgba(
            engine, width, height, generateMipmaps,
            kept->data(), kept->size(),
            [](void* u) { delete static_cast<std::vector<uint8_t>*>(u); },
            kept,
            flushAfterUpload);
}

void FilamentImageQuad::updateFrameRgba(filament::Engine* engine, std::vector<uint8_t>&& rgba) {
    if (engine == nullptr || texture == nullptr || rgba.empty()) return;
    texture->setImage(*engine, 0,
            pixelBufferFromVector(std::move(rgba),
                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
}

void FilamentImageQuad::destroyTexture(filament::Engine* engine, filament::Texture* tex) {
    if (engine != nullptr && tex != nullptr) {
        engine->destroy(tex);
    }
}

void FilamentImageQuad::show(filament::Scene* scene) {
    if (scene != nullptr && entity && !inScene) {
        scene->addEntity(entity);
        inScene = true;
    }
}

void FilamentImageQuad::hide(filament::Scene* scene) {
    if (scene != nullptr && inScene) {
        scene->remove(entity);
        inScene = false;
    }
}

void FilamentImageQuad::destroy(filament::Engine* engine, filament::Scene* scene) {
    hide(scene);
    if (entity) {
        if (engine != nullptr) {
            engine->destroy(entity);
        }
        utils::EntityManager::get().destroy(entity);
        entity = {};
    }
    if (texture != nullptr) {
        if (engine != nullptr) engine->destroy(texture);
        texture = nullptr;
    }
    if (materialInstance != nullptr) {
        if (engine != nullptr) engine->destroy(materialInstance);
        materialInstance = nullptr;
    }
    if (vertexBuffer != nullptr) {
        if (engine != nullptr) engine->destroy(vertexBuffer);
        vertexBuffer = nullptr;
    }
    if (indexBuffer != nullptr) {
        if (engine != nullptr) engine->destroy(indexBuffer);
        indexBuffer = nullptr;
    }
}
