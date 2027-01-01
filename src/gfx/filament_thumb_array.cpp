#include "gfx/filament_thumb_array.hpp"

#include <filament/Engine.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/Scene.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>
#include <filament/VertexBuffer.h>
#include <math/vec3.h>

#include <cstddef>
#include <utility>

namespace {

using filament::math::float3;

filament::TextureSampler thumbArraySampler() {
    return filament::TextureSampler(
            filament::TextureSampler::MinFilter::LINEAR_MIPMAP_LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
}

void configureThumbVertex(filament::VertexBuffer::Builder& b) {
    b.attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
            offsetof(ThumbVertex, x), sizeof(ThumbVertex))
     .attribute(filament::VertexAttribute::COLOR, 0, filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(ThumbVertex, r), sizeof(ThumbVertex))
     .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(ThumbVertex, u), sizeof(ThumbVertex))
     .attribute(filament::VertexAttribute::UV1, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(ThumbVertex, layer), sizeof(ThumbVertex));
}

}  // namespace

bool FilamentThumbArray::ensureAllocated(
        filament::Engine* engine,
        filament::Material* thumbMaterial,
        const uint32_t dim,
        const uint32_t layers,
        const uint8_t mipLevels,
        const float clearLinear) {
    if (arrayTexture != nullptr || engine == nullptr || thumbMaterial == nullptr) {
        return false;
    }

    arrayTexture = filament::Texture::Builder()
            .width(dim)
            .height(dim)
            .depth(layers)
            .levels(mipLevels)
            .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
            .format(filament::Texture::InternalFormat::SRGB8_A8)
            .build(*engine);

    if (materialInstance == nullptr) {
        materialInstance = thumbMaterial->createInstance();
        materialInstance->setParameter("background", float3{clearLinear, clearLinear, clearLinear});
    }
    materialInstance->setParameter("thumbs", arrayTexture, thumbArraySampler());
    return true;
}

void FilamentThumbArray::setBackgroundColor(const float r, const float g, const float b) {
    if (materialInstance != nullptr) {
        materialInstance->setParameter("background", float3{r, g, b});
    }
}

void FilamentThumbArray::uploadMipRegion(
        filament::Engine* engine,
        const uint8_t level,
        const uint32_t xOff, const uint32_t yOff,
        const uint32_t layer,
        const uint32_t width, const uint32_t height,
        std::vector<uint8_t>&& rgba) {
    if (engine == nullptr || arrayTexture == nullptr || width == 0 || height == 0 || rgba.empty()) return;
    arrayTexture->setImage(*engine, level,
            xOff, yOff, layer,
            width, height, 1,
            pixelBufferFromVector(std::move(rgba),
                    filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
}

void FilamentThumbArray::uploadMesh(
        filament::Engine* engine,
        filament::Scene* scene,
        std::vector<ThumbVertex> vertices,
        std::vector<uint32_t> indices,
        const bool addToScene) {
    mesh.upload(engine, scene, materialInstance,
            std::move(vertices), std::move(indices),
            configureThumbVertex,
            /*priority=*/4, /*cull=*/false,
            /*minVertexCapacity=*/4096, /*minIndexCapacity=*/6144,
            DynamicRenderableMesh<ThumbVertex, uint32_t>::defaultUnitBounds(),
            addToScene);
}

bool FilamentThumbArray::transferTextureFrom(
        FilamentThumbArray& src,
        filament::Scene* srcScene,
        filament::Material* thumbMaterial,
        const float clearLinear) {
    if (src.arrayTexture == nullptr || src.materialInstance == nullptr) {
        return false;
    }
    if (materialInstance == nullptr) {
        if (thumbMaterial == nullptr) return false;
        materialInstance = thumbMaterial->createInstance();
        materialInstance->setParameter("background", float3{clearLinear, clearLinear, clearLinear});
    }
    std::swap(arrayTexture, src.arrayTexture);
    const filament::TextureSampler sampler = thumbArraySampler();
    materialInstance->setParameter("thumbs", arrayTexture, sampler);
    if (src.arrayTexture != nullptr) {
        src.materialInstance->setParameter("thumbs", src.arrayTexture, sampler);
    } else {
        src.mesh.hide(srcScene);
    }
    return true;
}

void FilamentThumbArray::show(filament::Scene* scene) {
    mesh.show(scene);
}

void FilamentThumbArray::hide(filament::Scene* scene) {
    mesh.hide(scene);
}

void FilamentThumbArray::destroy(filament::Engine* engine, filament::Scene* scene) {
    mesh.destroy(engine, scene);
    if (arrayTexture != nullptr) {
        if (engine != nullptr) engine->destroy(arrayTexture);
        arrayTexture = nullptr;
    }
    if (materialInstance != nullptr) {
        if (engine != nullptr) engine->destroy(materialInstance);
        materialInstance = nullptr;
    }
}
