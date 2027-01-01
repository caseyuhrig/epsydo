#pragma once

#include "ui/ui_primitives.hpp"

#include <backend/BufferDescriptor.h>
#include <backend/PixelBufferDescriptor.h>
#include <filament/Box.h>
#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/MaterialInstance.h>
#include <filament/RenderableManager.h>
#include <filament/Scene.h>
#include <filament/Texture.h>
#include <filament/VertexBuffer.h>
#include <utils/Entity.h>
#include <utils/EntityManager.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>
#include <vector>

struct QuadVertex {
    float x, y, z;
    float u, v;
};

inline uint32_t mipLevelsFor(const int width, const int height) {
    uint32_t levels = 1;
    int extent = std::max(width, height);
    while (extent > 1) {
        extent >>= 1;
        levels++;
    }
    return levels;
}

inline void configureQuadVertex(filament::VertexBuffer::Builder& b) {
    b.attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
            offsetof(QuadVertex, x), sizeof(QuadVertex))
     .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(QuadVertex, u), sizeof(QuadVertex));
}

inline void configureUiVertex(filament::VertexBuffer::Builder& b) {
    b.attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
            offsetof(UiVertex, x), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::COLOR, 0, filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(UiVertex, r), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(UiVertex, u), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::UV1, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(UiVertex, mode), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::CUSTOM0, 0, filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(UiVertex, halfW), sizeof(UiVertex));
}

inline filament::Texture::PixelBufferDescriptor pixelBufferFromVector(
        std::vector<uint8_t>&& bytes,
        const filament::Texture::Format fmt = filament::Texture::Format::RGBA,
        const filament::Texture::Type type = filament::Texture::Type::UBYTE) {
    auto* kept = new std::vector<uint8_t>(std::move(bytes));
    return filament::Texture::PixelBufferDescriptor(
            kept->data(),
            kept->size(),
            fmt,
            type,
            [](void*, size_t, void* user) {
                delete static_cast<std::vector<uint8_t>*>(user);
            },
            kept);
}

template <typename T>
inline filament::backend::BufferDescriptor bufferDescriptorFromVector(std::vector<T>&& vec) {
    auto* kept = new std::vector<T>(std::move(vec));
    return {
            kept->data(),
            kept->size() * sizeof(T),
            [](void*, size_t, void* user) {
                delete static_cast<std::vector<T>*>(user);
            },
            kept,
    };
}

template <typename VertexT, typename IndexT = uint32_t>
class DynamicRenderableMesh {
    static_assert(std::is_same_v<IndexT, uint16_t> || std::is_same_v<IndexT, uint32_t>,
            "DynamicRenderableMesh IndexT must be uint16_t or uint32_t");

public:
    utils::Entity entity;
    filament::VertexBuffer* vb = nullptr;
    filament::IndexBuffer* ib = nullptr;
    size_t vertexCapacity = 0;
    size_t indexCapacity = 0;
    bool built = false;
    bool visibleInScene = false;

    DynamicRenderableMesh() = default;

    DynamicRenderableMesh(const DynamicRenderableMesh&) = delete;
    DynamicRenderableMesh& operator=(const DynamicRenderableMesh&) = delete;

    DynamicRenderableMesh(DynamicRenderableMesh&& other) noexcept
            : entity(std::exchange(other.entity, utils::Entity{})),
              vb(std::exchange(other.vb, nullptr)),
              ib(std::exchange(other.ib, nullptr)),
              vertexCapacity(std::exchange(other.vertexCapacity, 0)),
              indexCapacity(std::exchange(other.indexCapacity, 0)),
              built(std::exchange(other.built, false)),
              visibleInScene(std::exchange(other.visibleInScene, false)),
              lastEngine_(std::exchange(other.lastEngine_, nullptr)),
              lastScene_(std::exchange(other.lastScene_, nullptr)) {}

    DynamicRenderableMesh& operator=(DynamicRenderableMesh&& other) noexcept {
        if (this != &other) {
            if (hasLiveResources()) {
                destroy(lastEngine_, lastScene_);
            }
            entity = std::exchange(other.entity, utils::Entity{});
            vb = std::exchange(other.vb, nullptr);
            ib = std::exchange(other.ib, nullptr);
            vertexCapacity = std::exchange(other.vertexCapacity, 0);
            indexCapacity = std::exchange(other.indexCapacity, 0);
            built = std::exchange(other.built, false);
            visibleInScene = std::exchange(other.visibleInScene, false);
            lastEngine_ = std::exchange(other.lastEngine_, nullptr);
            lastScene_ = std::exchange(other.lastScene_, nullptr);
        }
        return *this;
    }

    ~DynamicRenderableMesh() {
        if (hasLiveResources()) {
            destroy(lastEngine_, lastScene_);
        }
    }

    static filament::Box defaultUnitBounds() {
        filament::Box bounds;
        bounds.set({-1.0f, -1.0f, -0.01f}, {1.0f, 1.0f, 0.01f});
        return bounds;
    }

    template <typename ConfigureVertexFn>
    void upload(
            filament::Engine* engine,
            filament::Scene* scene,
            filament::MaterialInstance* materialInstance,
            std::vector<VertexT> vertices,
            std::vector<IndexT> indices,
            ConfigureVertexFn&& configureVertexAttrs,
            const uint8_t priority = 4,
            const bool cull = false,
            const size_t minVertexCapacity = 16,
            const size_t minIndexCapacity = 24,
            const filament::Box& bounds = defaultUnitBounds(),
            const bool addToScene = true) {
        if (engine == nullptr || scene == nullptr || materialInstance == nullptr) {
            return;
        }
        lastEngine_ = engine;
        lastScene_ = scene;

        if (vertices.empty() || indices.empty()) {
            hide(scene);
            return;
        }

        const auto vertCount = static_cast<uint32_t>(vertices.size());
        const auto idxCount = static_cast<uint32_t>(indices.size());
        // Spare trailing vertex so Vulkan strided attribute fetches on the final vertex stay in bounds.
        vertices.push_back(VertexT{});

        if (!entity) {
            entity = utils::EntityManager::get().create();
        }

        filament::VertexBuffer* oldVb = nullptr;
        filament::IndexBuffer* oldIb = nullptr;
        bool recreated = false;

        if (vb == nullptr || vertCount > vertexCapacity) {
            oldVb = vb;
            vertexCapacity = std::max(std::bit_ceil(static_cast<size_t>(vertCount)),
                    std::max<size_t>(minVertexCapacity, 1));
            filament::VertexBuffer::Builder builder;
            builder.vertexCount(static_cast<uint32_t>(vertexCapacity + 1))
                   .bufferCount(1);
            configureVertexAttrs(builder);
            vb = builder.build(*engine);
            recreated = true;
        }

        if (ib == nullptr || idxCount > indexCapacity) {
            oldIb = ib;
            indexCapacity = std::max(std::bit_ceil(static_cast<size_t>(idxCount)),
                    std::max<size_t>(minIndexCapacity, 1));
            constexpr auto indexType = std::is_same_v<IndexT, uint16_t>
                    ? filament::IndexBuffer::IndexType::USHORT
                    : filament::IndexBuffer::IndexType::UINT;
            ib = filament::IndexBuffer::Builder()
                    .indexCount(static_cast<uint32_t>(indexCapacity))
                    .bufferType(indexType)
                    .build(*engine);
            recreated = true;
        }

        vb->setBufferAt(*engine, 0, bufferDescriptorFromVector(std::move(vertices)));
        ib->setBuffer(*engine, bufferDescriptorFromVector(std::move(indices)));

        auto& rm = engine->getRenderableManager();
        if (!built) {
            filament::RenderableManager::Builder(1)
                    .boundingBox(bounds)
                    .material(0, materialInstance)
                    .geometry(0, filament::RenderableManager::PrimitiveType::TRIANGLES,
                            vb, ib, 0, idxCount)
                    .priority(priority)
                    .culling(cull)
                    .receiveShadows(false)
                    .castShadows(false)
                    .build(*engine, entity);
            built = true;
        } else {
            const auto instance = rm.getInstance(entity);
            rm.setGeometryAt(instance, 0, filament::RenderableManager::PrimitiveType::TRIANGLES,
                    vb, ib, 0, idxCount);
        }

        if (addToScene && !visibleInScene) {
            scene->addEntity(entity);
            visibleInScene = true;
        }

        if (recreated && (oldVb != nullptr || oldIb != nullptr)) {
            engine->flushAndWait();
            if (oldVb != nullptr) engine->destroy(oldVb);
            if (oldIb != nullptr) engine->destroy(oldIb);
        }
    }

    void show(filament::Scene* scene) {
        if (scene != nullptr && built && !visibleInScene) {
            scene->addEntity(entity);
            visibleInScene = true;
        }
    }

    void hide(filament::Scene* scene) {
        if (scene != nullptr && visibleInScene) {
            scene->remove(entity);
            visibleInScene = false;
        }
    }

    void destroy(filament::Engine* engine, filament::Scene* scene) {
        hide(scene);
        if (built) {
            if (engine != nullptr) {
                engine->destroy(entity);
            }
            utils::EntityManager::get().destroy(entity);
            entity = {};
            built = false;
        } else if (entity) {
            utils::EntityManager::get().destroy(entity);
            entity = {};
        }
        if (vb != nullptr) {
            if (engine != nullptr) {
                engine->destroy(vb);
            }
            vb = nullptr;
        }
        if (ib != nullptr) {
            if (engine != nullptr) {
                engine->destroy(ib);
            }
            ib = nullptr;
        }
        vertexCapacity = 0;
        indexCapacity = 0;
        lastEngine_ = nullptr;
        lastScene_ = nullptr;
    }

private:
    bool hasLiveResources() const {
        return visibleInScene || built || static_cast<bool>(entity) || vb != nullptr || ib != nullptr;
    }

    filament::Engine* lastEngine_ = nullptr;
    filament::Scene* lastScene_ = nullptr;
};
