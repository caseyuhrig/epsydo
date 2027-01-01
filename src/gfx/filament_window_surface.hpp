#pragma once

#include "gfx/filament_helpers.hpp"
#include "gfx/filament_runtime.hpp"
#include "platform/platform.hpp"
#include "ui/ui_primitives.hpp"

#include <filament/Camera.h>
#include <filament/Engine.h>
#include <filament/MaterialInstance.h>
#include <filament/Renderer.h>
#include <filament/Scene.h>
#include <filament/SwapChain.h>
#include <filament/Texture.h>
#include <filament/View.h>
#include <utils/Entity.h>
#include <GLFW/glfw3.h>

#include <cstdint>
#include <vector>

struct WindowSlot {
    int index = 0;
    GLFWwindow* window = nullptr;
    filament::SwapChain* swapChain = nullptr;
    filament::Renderer* renderer = nullptr;
    filament::View* view = nullptr;
    int viewportWidth = 0;
    int viewportHeight = 0;
    int swapChainWidth = 0;
    int swapChainHeight = 0;
};

// Reusable per-window Filament/Vulkan rendering surface paired with any UiWindow.
// Owns the window's Scene, ortho Camera, double-buffered WindowSlot[2] swapchains/renderers/views,
// UI material instance, font-atlas binding state, and UI overlay mesh.
struct FilamentWindowSurface {
    filament::Engine* engine = nullptr;  // Non-owning pointer to FilamentRuntime::engine
    filament::Scene* scene = nullptr;
    filament::Camera* camera = nullptr;
    utils::Entity cameraEntity;

    WindowSlot slots[2];
    int activeSlot = 0;

    filament::MaterialInstance* uiMaterialInstance = nullptr;
    int boundUiFontDpiKey = 0;
    filament::Texture* boundUiFontTexture = nullptr;
    uint64_t boundUiFontGen = 0;
    DynamicRenderableMesh<UiVertex, uint32_t> uiMesh;

    WindowSlot& active() { return slots[activeSlot]; }
    const WindowSlot& active() const { return slots[activeSlot]; }
    WindowSlot& standby() { return slots[1 - activeSlot]; }
    GLFWwindow* activeWindow() const { return slots[activeSlot].window; }

    // Creates Scene, orthographic Camera, active slot SwapChain, and both slots' Renderer + View.
    // Expects slots[0..1].window to already be created and attached to windowHost.
    void initSceneAndSlots(filament::Engine* eng, platform::WindowHost& host, float clearSrgb);

    void setClearColor(float r, float g, float b, float a = 1.0f);
    void setSlotViewport(WindowSlot& slot, int left, int bottom, int width, int height);
    void flush() const;
    void flushAndWait() const;
    bool ensureSwapChainSized(WindowSlot& slot, int fbWidth, int fbHeight, platform::WindowHost& host, bool& outResized);
    bool presentSlot(WindowSlot& slot, bool mustPresent);

    bool isUiFontBindingStale(const FilamentRuntime& gfx, float dpiScale) const;
    void ensureUiMaterialInitialized(FilamentRuntime& gfx, float dpiScale);
    void syncUiFontTexture(FilamentRuntime& gfx, float dpiScale);
    void uploadUiMesh(std::vector<UiVertex> vertices, std::vector<uint32_t> indices);
    void showUiMesh();
    void hideUiMesh();

    // Destroys UI mesh/material, swapchains/views/renderers, camera, scene, and GLFW windows.
    // Callers owning additional scene renderables must destroy them BEFORE calling destroy().
    void destroy();
};
