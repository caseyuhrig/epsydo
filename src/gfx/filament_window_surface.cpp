#include "gfx/filament_window_surface.hpp"

#include <filament/Material.h>
#include <filament/TextureSampler.h>
#include <filament/Viewport.h>
#include <utils/EntityManager.h>

#include <utility>

void FilamentWindowSurface::initSceneAndSlots(
        filament::Engine* eng, platform::WindowHost& host, const float clearSrgb) {
    engine = eng;
    slots[0].index = 0;
    slots[1].index = 1;

    scene = engine->createScene();
    cameraEntity = utils::EntityManager::get().create();
    camera = engine->createCamera(cameraEntity);
    camera->setProjection(filament::Camera::Projection::ORTHO, -1.0, 1.0, -1.0, 1.0, -1.0, 1.0);

    filament::Renderer::ClearOptions clear;
    clear.clearColor = {clearSrgb, clearSrgb, clearSrgb, 1.0f};
    clear.clear = true;

    filament::Renderer::DisplayInfo displayInfo;
    displayInfo.refreshRate = 0.0f;  // Let Vulkan FIFO handle VSync; don't drop live resize frames.

    for (WindowSlot& slot : slots) {
        if (slot.window == nullptr) continue;
        // Only create the active slot's SwapChain up front; the hidden standby slot creates its
        // SwapChain lazily at its exact target dimensions without an extra destroy/flush.
        if (slot.index == activeSlot) {
            slot.swapChain = engine->createSwapChain(host.nativeSwapChainHandle(slot.window));
            host.getClientSize(slot.index, slot.swapChainWidth, slot.swapChainHeight);
        }
        slot.renderer = engine->createRenderer();
        slot.renderer->setDisplayInfo(displayInfo);
        slot.renderer->setClearOptions(clear);
        slot.view = engine->createView();
        slot.view->setScene(scene);
        slot.view->setCamera(camera);
        slot.view->setPostProcessingEnabled(false);
        slot.view->setShadowingEnabled(false);
    }
}

void FilamentWindowSurface::setClearColor(const float r, const float g, const float b, const float a) {
    filament::Renderer::ClearOptions clear;
    clear.clearColor = {r, g, b, a};
    clear.clear = true;
    for (WindowSlot& slot : slots) {
        if (slot.renderer != nullptr) {
            slot.renderer->setClearOptions(clear);
        }
    }
}

void FilamentWindowSurface::setSlotViewport(
        WindowSlot& slot, const int left, const int bottom, const int width, const int height) {
    if (slot.view != nullptr && width > 0 && height > 0) {
        slot.view->setViewport({left, bottom, static_cast<uint32_t>(width), static_cast<uint32_t>(height)});
    }
}

void FilamentWindowSurface::flush() const {
    if (engine != nullptr) {
        engine->flush();
    }
}

void FilamentWindowSurface::flushAndWait() const {
    if (engine != nullptr) {
        engine->flushAndWait();
    }
}

bool FilamentWindowSurface::ensureSwapChainSized(
        WindowSlot& slot, const int fbWidth, const int fbHeight,
        platform::WindowHost& host, bool& outResized) {
    outResized = (slot.swapChain == nullptr || fbWidth != slot.swapChainWidth || fbHeight != slot.swapChainHeight);
    if (!outResized) return true;
    if (engine == nullptr || slot.window == nullptr) return false;
    if (slot.swapChain != nullptr) {
        engine->flushAndWait();
        engine->destroy(slot.swapChain);
        slot.swapChain = nullptr;
    }
    slot.swapChain = engine->createSwapChain(host.nativeSwapChainHandle(slot.window));
    if (slot.swapChain == nullptr) return false;
    slot.swapChainWidth = fbWidth;
    slot.swapChainHeight = fbHeight;
    return true;
}

bool FilamentWindowSurface::presentSlot(WindowSlot& slot, const bool mustPresent) {
    if (engine == nullptr || slot.renderer == nullptr || slot.swapChain == nullptr || slot.view == nullptr) {
        return false;
    }
    const int maxAttempts = mustPresent ? 2 : 1;
    for (int attempt = 0; attempt < maxAttempts; attempt++) {
        if (slot.renderer->beginFrame(slot.swapChain)) {
            slot.renderer->render(slot.view);
            slot.renderer->endFrame();
            return true;
        }
        if (mustPresent) {
            engine->flushAndWait();
        }
    }
    return false;
}

bool FilamentWindowSurface::isUiFontBindingStale(const FilamentRuntime& gfx, const float dpiScale) const {
    if (!uiMesh.visibleInScene) return false;
    const int curDpiKey = FilamentRuntime::quantizeDpi(dpiScale);
    if (curDpiKey != boundUiFontDpiKey) return true;
    if (const FilamentRuntime::DpiFontEntry* entry = gfx.findFont(curDpiKey); entry != nullptr) {
        if (entry->texture != boundUiFontTexture || entry->uploadedGen != boundUiFontGen) {
            return true;
        }
    }
    return false;
}

void FilamentWindowSurface::ensureUiMaterialInitialized(FilamentRuntime& gfx, const float dpiScale) {
    if (engine == nullptr) return;
    if (uiMaterialInstance == nullptr && gfx.uiMaterial != nullptr) {
        uiMaterialInstance = gfx.uiMaterial->createInstance();
        filament::TextureSampler sampler(
                filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        uiMaterialInstance->setParameter("iconAtlas", gfx.iconArrayTexture, sampler);
        boundUiFontDpiKey = 0;
        boundUiFontTexture = nullptr;
        boundUiFontGen = 0;
    }
    syncUiFontTexture(gfx, dpiScale);
}

void FilamentWindowSurface::syncUiFontTexture(FilamentRuntime& gfx, const float dpiScale) {
    const int dpiKey = FilamentRuntime::quantizeDpi(dpiScale);
    FilamentRuntime::DpiFontEntry& entry = gfx.getOrCreateFont(dpiScale);
    if (uiMaterialInstance != nullptr && entry.texture != nullptr &&
        (boundUiFontDpiKey != dpiKey || boundUiFontTexture != entry.texture)) {
        filament::TextureSampler sampler(
                filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        uiMaterialInstance->setParameter("fontAtlas", entry.texture, sampler);
        boundUiFontDpiKey = dpiKey;
        boundUiFontTexture = entry.texture;
    }
    boundUiFontGen = entry.uploadedGen;
}

void FilamentWindowSurface::uploadUiMesh(std::vector<UiVertex> vertices, std::vector<uint32_t> indices) {
    uiMesh.upload(engine, scene, uiMaterialInstance,
            std::move(vertices), std::move(indices),
            configureUiVertex,
            /*priority=*/6, /*cull=*/false,
            /*minVertexCapacity=*/16384, /*minIndexCapacity=*/24576);
}

void FilamentWindowSurface::showUiMesh() {
    uiMesh.show(scene);
}

void FilamentWindowSurface::hideUiMesh() {
    uiMesh.hide(scene);
}

void FilamentWindowSurface::destroy() {
    if (engine != nullptr) {
        uiMesh.destroy(engine, scene);
        if (uiMaterialInstance != nullptr) {
            engine->destroy(uiMaterialInstance);
            uiMaterialInstance = nullptr;
        }
        boundUiFontDpiKey = 0;
        boundUiFontTexture = nullptr;
        boundUiFontGen = 0;

        for (WindowSlot& slot : slots) {
            if (slot.view != nullptr) {
                engine->destroy(slot.view);
                slot.view = nullptr;
            }
            if (slot.renderer != nullptr) {
                engine->destroy(slot.renderer);
                slot.renderer = nullptr;
            }
            if (slot.swapChain != nullptr) {
                engine->destroy(slot.swapChain);
                slot.swapChain = nullptr;
            }
        }
        if (cameraEntity) {
            engine->destroyCameraComponent(cameraEntity);
            utils::EntityManager::get().destroy(cameraEntity);
            cameraEntity = {};
            camera = nullptr;
        }
        if (scene != nullptr) {
            engine->destroy(scene);
            scene = nullptr;
        }
        engine = nullptr;
    }
    for (WindowSlot& slot : slots) {
        if (slot.window != nullptr) {
            glfwDestroyWindow(slot.window);
            slot.window = nullptr;
        }
    }
}
