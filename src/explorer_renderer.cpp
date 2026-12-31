#include "explorer_window.h"

#include <filament/Box.h>
#include <filament/Camera.h>
#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/RenderableManager.h>
#include <filament/Renderer.h>
#include <filament/Scene.h>
#include <filament/SwapChain.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>
#include <filament/TransformManager.h>
#include <filament/VertexBuffer.h>
#include <filament/View.h>
#include <filament/Viewport.h>
#include <math/mat4.h>
#include <math/vec3.h>
#include <utils/EntityManager.h>

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using filament::math::float3;
using filament::math::mat4f;

// =============================================================================
// Shared Filament scene, double-slot SwapChain rendering, star & UI mesh upload
// =============================================================================

void ExplorerWindow::applyExplorerRoundedCorners() {
    const bool wantRound = thumbnailMode && !explorerMaximized;
    windowHost.setRoundedCorners(0, wantRound);
    windowHost.setRoundedCorners(1, wantRound);
}

void ExplorerWindow::applyBackgroundClearColors() {
    const bool pureBlack = !thumbnailMode && !showingEmptyMessage && blackBackground;
    if (materialInstance != nullptr) {
        materialInstance->setParameter("background",
                pureBlack ? float3{0.0f, 0.0f, 0.0f} : float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
    }
    if (thumbMaterialInstance != nullptr) {
        auto srgbToLinearExact = [](const float s) -> float {
            return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
        };
        const float cr = srgbToLinearExact(explorerTheme.contentBg.rf());
        const float cg = srgbToLinearExact(explorerTheme.contentBg.gf());
        const float cb = srgbToLinearExact(explorerTheme.contentBg.bf());
        thumbMaterialInstance->setParameter("background", float3{cr, cg, cb});
    }
    thumbCache.setBackdropRgb(explorerTheme.contentBg.r, explorerTheme.contentBg.g, explorerTheme.contentBg.b);

    filament::Renderer::ClearOptions clear;
    if (thumbnailMode) {
        clear.clearColor = {
            explorerTheme.contentBg.rf(),
            explorerTheme.contentBg.gf(),
            explorerTheme.contentBg.bf(),
            1.0f
        };
    } else {
        clear.clearColor = pureBlack
                ? filament::math::float4{0.0f, 0.0f, 0.0f, 1.0f}
                : filament::math::float4{CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f};
    }
    clear.clear = true;
    for (WindowSlot& slot : slots) {
        if (slot.renderer != nullptr) {
            slot.renderer->setClearOptions(clear);
        }
    }
}

void ExplorerWindow::setSceneMode(const bool showThumbnails) {
    if (showThumbnails) {
        if (quadInScene && scene != nullptr) {
            scene->remove(quadEntity);
            quadInScene = false;
        }
        thumbGridMesh.show(scene);
        uiMesh.show(scene);
    } else {
        thumbGridMesh.hide(scene);
        uiMesh.hide(scene);
        if (overlays.anyVisible(*this)) {
            uiDirty = true;
        }
        if ((hasLoadedImage || showingEmptyMessage) && !quadInScene) {
            scene->addEntity(quadEntity);
            quadInScene = true;
        }
    }
    applyExplorerRoundedCorners();
}

void ExplorerWindow::rebuildStarOverlayMesh(const int fbWidth, const int fbHeight) {
    if (starMaterialInstance == nullptr || engine == nullptr || scene == nullptr) {
        starDirty = false;
        return;
    }

    std::vector<QuadVertex> vertices;
    std::vector<uint32_t> indices;

    const auto appendStar = [&](const float x0, const float y0, const float x1, const float y1,
                                const float vpW, const float vpH) {
        const float ndcX0 = (x0 / vpW) * 2.0f - 1.0f;
        const float ndcX1 = (x1 / vpW) * 2.0f - 1.0f;
        const float ndcY0 = 1.0f - (y0 / vpH) * 2.0f;
        const float ndcY1 = 1.0f - (y1 / vpH) * 2.0f;

        const auto base = static_cast<uint32_t>(vertices.size());
        // UV0 spans [-1, 1]^2 with +Y up so sdStar5 points upright.
        vertices.push_back({ndcX0, ndcY0, 0.0f, -1.0f,  1.0f});
        vertices.push_back({ndcX1, ndcY0, 0.0f,  1.0f,  1.0f});
        vertices.push_back({ndcX1, ndcY1, 0.0f,  1.0f, -1.0f});
        vertices.push_back({ndcX0, ndcY1, 0.0f, -1.0f, -1.0f});
        indices.push_back(base + 0);
        indices.push_back(base + 1);
        indices.push_back(base + 2);
        indices.push_back(base + 0);
        indices.push_back(base + 2);
        indices.push_back(base + 3);
    };

    if (thumbnailMode) {
        if (!thumbFiles.empty() && !favorites.empty() && fbWidth > 0 && fbHeight > 0) {
            const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
            const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
            int firstRow = 0, lastRow = -1;
            m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
            const float starSize = std::clamp(static_cast<float>(thumbLayout.cellSize) * 0.14f, 18.0f, 30.0f);
            const float margin = 6.0f;
            const float vpW = static_cast<float>(m.fbWidth);
            const float vpH = static_cast<float>(m.fbHeight);
            const float gridTop = static_cast<float>(m.gridY);
            const float gridBot = static_cast<float>(m.gridY + m.gridH);

            for (int row = firstRow; row <= lastRow; row++) {
                size_t rowStart = 0, rowEnd = 0;
                m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
                for (size_t idx = rowStart; idx < rowEnd; idx++) {
                    if (isThumbDirectory(idx)) continue;
                    if (!favorites.contains(thumbFiles[idx])) continue;
                    const ThumbTileBox box = m.tileAt(idx, thumbLayout.cellSize, pad);
                    const float cellY = static_cast<float>(m.gridY) + box.y - static_cast<float>(thumbScrollY);
                    const float x1 = box.x + box.w - margin;
                    const float x0 = x1 - starSize;
                    const float y0 = cellY + margin;
                    const float y1 = y0 + starSize;
                    if (y0 < gridTop || y1 > gridBot) continue;
                    appendStar(x0, y0, x1, y1, vpW, vpH);
                }
            }
        }
    } else if (!showingEmptyMessage && hasLoadedImage && !currentFilePath.empty() &&
               favorites.contains(currentFilePath) && fbWidth > 0 && fbHeight > 0) {
        float vpW = static_cast<float>(fbWidth);
        float vpH = static_cast<float>(fbHeight);
        float imgW = vpW;
        float imgH = vpH;
        float imgRight = vpW;
        float imgTop = 0.0f;

        if (useMonitorBackdropWindow()) {
            int vl = 0, vt = 0, vw = fbWidth, vh = fbHeight;
            activeImageViewportSize(fbWidth, fbHeight, vl, vt, vw, vh);
            vpW = static_cast<float>(std::max(1, vw));
            vpH = static_cast<float>(std::max(1, vh));
            imgW = vpW;
            imgH = vpH;
            imgRight = vpW;
            imgTop = 0.0f;
        } else if (effectiveImageWidth() > 0 && effectiveImageHeight() > 0) {
            const double windowAspect = static_cast<double>(fbWidth) / static_cast<double>(fbHeight);
            const double imageAspect = static_cast<double>(effectiveImageWidth()) / static_cast<double>(effectiveImageHeight());
            float scaleX = 1.0f;
            float scaleY = 1.0f;
            if (windowAspect > imageAspect) {
                scaleX = static_cast<float>(imageAspect / windowAspect);
            } else if (windowAspect < imageAspect) {
                scaleY = static_cast<float>(windowAspect / imageAspect);
            }
            imgW = vpW * scaleX;
            imgH = vpH * scaleY;
            imgRight = (vpW + imgW) * 0.5f;
            imgTop = (vpH - imgH) * 0.5f;
        }

        const float starSize = std::clamp(std::min(imgW, imgH) * 0.07f, 20.0f, 40.0f);
        const float margin = std::clamp(starSize * 0.30f, 6.0f, 14.0f);
        const float x1 = imgRight - margin;
        const float x0 = x1 - starSize;
        const float y0 = imgTop + margin;
        const float y1 = y0 + starSize;
        appendStar(x0, y0, x1, y1, vpW, vpH);
    }

    starMesh.upload(engine, scene, starMaterialInstance,
            std::move(vertices), std::move(indices),
            configureQuadVertex,
            /*priority=*/5, /*cull=*/false,
            /*minVertexCapacity=*/16, /*minIndexCapacity=*/24);

    starDirty = false;
}

void ExplorerWindow::updateSlotLayout(WindowSlot& slot, const int explicitWidth, const int explicitHeight) {
    if (slot.window == nullptr || slot.view == nullptr) return;
    int fbWidth = explicitWidth;
    int fbHeight = explicitHeight;
    if (fbWidth <= 0 || fbHeight <= 0) {
        windowHost.getClientSize(slot.index, fbWidth, fbHeight);
        if (fbWidth <= 0 || fbHeight <= 0) {
            glfwGetFramebufferSize(slot.window, &fbWidth, &fbHeight);
        }
    }
    if (fbWidth <= 0 || fbHeight <= 0) return;

    slot.viewportWidth = fbWidth;
    slot.viewportHeight = fbHeight;

    if (thumbnailMode) {
        slot.view->setViewport({0, 0, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)});
        prepareExplorerStateAndRegions(fbWidth, fbHeight);
        scheduleVisibleThumbnails(fbWidth, fbHeight);
        rebuildThumbGridMesh(fbWidth, fbHeight);
        rebuildStarOverlayMesh(fbWidth, fbHeight);
        rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
        return;
    }

    if (useMonitorBackdropWindow()) {
        int vpLeft = 0, vpTop = 0, vpW = fbWidth, vpH = fbHeight;
        activeImageViewportSize(fbWidth, fbHeight, vpLeft, vpTop, vpW, vpH);
        const int vpBottom = std::max(0, fbHeight - (vpTop + vpH));
        slot.view->setViewport({vpLeft, vpBottom,
                static_cast<uint32_t>(vpW), static_cast<uint32_t>(vpH)});
        applyImageQuadTransform(vpW, vpH);
        rebuildStarOverlayMesh(fbWidth, fbHeight);
        return;
    }

    slot.view->setViewport({0, 0, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)});
    applyImageQuadTransform(fbWidth, fbHeight);
    rebuildStarOverlayMesh(fbWidth, fbHeight);
}

bool ExplorerWindow::renderSlot(WindowSlot& slot, const bool waitForPresent, const bool revealIfFirst) {
    if (slot.window == nullptr || engine == nullptr || slot.renderer == nullptr) {
        return false;
    }
    if (glfwGetWindowAttrib(slot.window, GLFW_ICONIFIED) == GLFW_TRUE) return false;

    int fbWidth = 0;
    int fbHeight = 0;
    windowHost.getClientSize(slot.index, fbWidth, fbHeight);
    if (fbWidth <= 0 || fbHeight <= 0) return false;

    // Proactively recreate the Vulkan SwapChain BEFORE rendering whenever the HWND size changed.
    // Without this, Filament renders the first frame at the new viewport into the old swapchain size
    // (shifting vertically by oldH - newH and stretching), then rebuilds on VK_SUBOPTIMAL_KHR
    // and visibly jumps on the following frame.
    const bool swapChainResized =
            (slot.swapChain == nullptr || fbWidth != slot.swapChainWidth || fbHeight != slot.swapChainHeight);
    if (swapChainResized) {
        if (slot.swapChain != nullptr) {
            engine->flushAndWait();
            engine->destroy(slot.swapChain);
            slot.swapChain = nullptr;
        }
        slot.swapChain = engine->createSwapChain(windowHost.nativeSwapChainHandle(slot.window));
        if (slot.swapChain == nullptr) return false;
        slot.swapChainWidth = fbWidth;
        slot.swapChainHeight = fbHeight;
    }

    if (uiMesh.visibleInScene && shared != nullptr) {
        const int curDpiKey = SharedRuntime::quantizeUiDpi(currentDpiScale());
        if (curDpiKey != boundUiFontDpiKey) {
            uiDirty = true;
        } else if (const auto it = shared->uiFontsByDpi.find(curDpiKey); it != shared->uiFontsByDpi.end()) {
            if (it->second.texture != boundUiFontTexture || it->second.uploadedGen != boundUiFontGen) {
                uiDirty = true;
            }
        }
    }

    if (fbWidth != slot.viewportWidth || fbHeight != slot.viewportHeight) {
        updateSlotLayout(slot, fbWidth, fbHeight);
        if (!thumbnailMode && (overlays.anyVisible(*this) || uiMesh.visibleInScene)) {
            rebuildExplorerUiMesh(fbWidth, fbHeight);
        }
    } else {
        if (thumbnailMode && (thumbGridDirty || thumbQueueDirty || uiDirty)) {
            prepareExplorerStateAndRegions(fbWidth, fbHeight);
            if (thumbQueueDirty) scheduleVisibleThumbnails(fbWidth, fbHeight);
            if (thumbGridDirty) rebuildThumbGridMesh(fbWidth, fbHeight);
            if (uiDirty) rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
        } else if (!thumbnailMode && (overlays.anyVisible(*this) || uiMesh.visibleInScene) && uiDirty) {
            rebuildExplorerUiMesh(fbWidth, fbHeight);
        }
        if (starDirty) {
            rebuildStarOverlayMesh(fbWidth, fbHeight);
        }
    }

    int hudVpW = fbWidth;
    int hudVpH = fbHeight;
    if (!thumbnailMode && useMonitorBackdropWindow()) {
        int vl = 0, vt = 0;
        activeImageViewportSize(fbWidth, fbHeight, vl, vt, hudVpW, hudVpH);
    }
    updateHudOverlay(hudVpW, hudVpH);

    bool presented = false;
    const bool mustPresent = waitForPresent || swapChainResized;
    const int maxAttempts = mustPresent ? 2 : 1;
    for (int attempt = 0; attempt < maxAttempts; attempt++) {
        if (slot.renderer->beginFrame(slot.swapChain)) {
            slot.renderer->render(slot.view);
            slot.renderer->endFrame();
            presented = true;
            break;
        }
        if (mustPresent) {
            engine->flushAndWait();
        }
    }
    if (!presented) {
        needsRender = true;
        return false;
    }
    needsRender = false;
    lastPresentedWidth = fbWidth;
    lastPresentedHeight = fbHeight;
    resizePendingPresent = false;

    bool flushed = false;
    if (mustPresent || (revealIfFirst && !shown)) {
        engine->flushAndWait();
        flushed = true;
    }
    if (revealIfFirst && !shown) {
        windowHost.revealFirstWindow(slot.index);
        shown = true;
    }
    return flushed;
}

bool ExplorerWindow::swapToStandby(const WindowRect& targetRect, const std::optional<PixelRect>& targetClip) {
    WindowSlot& front = active();
    WindowSlot& back = standby();

    windowHost.moveAndResizeSlot(back.index, targetRect, /*isHidden=*/true, suppressResizeRender);
    if (targetClip.has_value()) {
        windowHost.applyClipRegion(back.index, *targetClip, false);
    } else {
        windowHost.clearClipRegion(back.index, false);
    }
    updateSlotLayout(back, targetRect.width, targetRect.height);
    if (!thumbnailMode && overlays.anyVisible(*this)) {
        uiDirty = true;
    }
    bool flushed = renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false);

    windowHost.swapVisibleSlots(front.index, back.index);
    activeSlot = 1 - activeSlot;
    // Present once more directly into the now-visible HWND so Windows DWM unconditionally
    // latches the Vulkan swapchain surface (presents while WS_VISIBLE==0 can be ignored by DWM).
    if (renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false)) {
        flushed = true;
    }
    return flushed;
}

void ExplorerWindow::syncUiFontTextureIfNeeded() {
    if (shared == nullptr) return;
    const float dpi = currentDpiScale();
    const int dpiKey = SharedRuntime::quantizeUiDpi(dpi);
    SharedRuntime::DpiFontEntry& entry = shared->getOrCreateUiFont(dpi);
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

void ExplorerWindow::ensureUiResourcesInitialized() {
    if (engine == nullptr || shared == nullptr) return;
    const float dpi = currentDpiScale();
    shared->ensureUiSharedInitialized(dpi);
    if (uiMaterialInstance == nullptr) {
        explorerTheme = ExplorerTheme::fromWindowsSystem();
        uiMaterialInstance = shared->uiMaterial->createInstance();
        filament::TextureSampler sampler(
                filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        uiMaterialInstance->setParameter("iconAtlas", shared->uiIconArrayTexture, sampler);
        boundUiFontDpiKey = 0;
        boundUiFontTexture = nullptr;
        boundUiFontGen = 0;
    }
    syncUiFontTextureIfNeeded();
    ensureNavTreeLoaded();
}

void ExplorerWindow::rebuildExplorerUiMesh(const int fbWidth, const int fbHeight, const bool alreadyPrepared) {
    if (engine == nullptr || scene == nullptr) return;
    if (!thumbnailMode && !overlays.anyVisible(*this)) {
        uiMesh.hide(scene);
        overlays.clearLayouts();
        modalLayout = {};
        uiDirty = false;
        return;
    }
    ensureUiResourcesInitialized();

    const float dpi = currentDpiScale();
    int uiOffX = 0, uiOffY = 0, uiW = fbWidth, uiH = fbHeight;
    if (!thumbnailMode && useMonitorBackdropWindow()) {
        activeImageViewportSize(fbWidth, fbHeight, uiOffX, uiOffY, uiW, uiH);
    }

    UiFontAtlas& uiFont = uiFontForWindow();
    std::vector<UiVertex> vertices;
    std::vector<uint32_t> indices;

    // If building the UI mesh rasterizes a new glyph/icon, Cobbletext repacks the entire atlas
    // (changing UVs of glyphs emitted earlier in the same pass). Re-emit once when atlasGeneration
    // advances so every vertex UV is guaranteed to match the uploaded atlas texture on Frame 1.
    for (int pass = 0; pass < 2; pass++) {
        const uint64_t genBefore = uiFont.atlasGeneration();
        vertices.clear();
        indices.clear();
        if (thumbnailMode) {
            if (pass == 0 && !alreadyPrepared) {
                prepareExplorerStateAndRegions(fbWidth, fbHeight);
            }
            explorerState.visibleCaptions = currentVisibleCaptions;
            explorerState.visibleTvOverlays = currentVisibleTvOverlays;
            explorerState.visibleSelectedTiles = currentSelectedTiles;
            buildExplorerUiMesh(explorerRegions, explorerTheme, explorerState, uiFont, vertices, indices);
        }
        overlays.appendMeshes(*this, uiOffX, uiOffY, uiW, uiH, dpi, uiFont, vertices, indices);
        if (uiFont.atlasGeneration() == genBefore) {
            break;
        }
    }
    syncUiFontTextureIfNeeded();

    uiMesh.upload(engine, scene, uiMaterialInstance,
            std::move(vertices), std::move(indices),
            configureUiVertex,
            /*priority=*/6, /*cull=*/false,
            /*minVertexCapacity=*/16384, /*minIndexCapacity=*/24576);
    uiDirty = false;
}

void ExplorerWindow::refreshSystemTheme() {
    explorerTheme = ExplorerTheme::fromWindowsSystem();
    applyBackgroundClearColors();
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::destroy() {
    if (destroyed) return;
    destroyed = true;
    log("Shutdown started");
    stopVideoPreview();
    if (activeProgressTask) {
        activeProgressTask->requestCancel();
        activeProgressTask.reset();
    }
    transferInProgress = false;
    overlays.contextMenu.close();
    modalActive = false;
    modalValidator = nullptr;
    modalOnComplete = nullptr;
    cancelAsyncFilterJob();
    windowHost.closeMetadataWindow(-1);
    // Hide the viewer immediately so quitting feels instant and never triggers "Not Responding"
    // while background thumbnail/prefetch workers finish any in-flight decode.
    windowHost.hideAllSlots();
    // Signal all background workers to stop in parallel before joining any of them.
    folderWatcher.requestStop();
    folderIndex.requestStop();
    prefetcher.requestStop();
    thumbCache.requestStop();
    if (shared != nullptr) shared->mediaArt.cancelWindow(windowId);
    folderWatcher.stop();
    folderIndex.stop();
    prefetcher.stop();
    thumbCache.stop();
    if (engine != nullptr) {
        engine->flushAndWait();
        uiMesh.destroy(engine, scene);
        if (uiMaterialInstance != nullptr) {
            engine->destroy(uiMaterialInstance);
            uiMaterialInstance = nullptr;
        }
        boundUiFontDpiKey = 0;
        boundUiFontTexture = nullptr;
        boundUiFontGen = 0;
        hudOverlay.destroy(engine, scene);
        starMesh.destroy(engine, scene);
        if (starMaterialInstance != nullptr) {
            engine->destroy(starMaterialInstance);
            starMaterialInstance = nullptr;
        }
        thumbGridMesh.destroy(engine, scene);
        if (thumbArrayTexture != nullptr) {
            engine->destroy(thumbArrayTexture);
            thumbArrayTexture = nullptr;
        }
        if (thumbMaterialInstance != nullptr) {
            engine->destroy(thumbMaterialInstance);
            thumbMaterialInstance = nullptr;
        }
        if (quadInScene && scene != nullptr) {
            scene->remove(quadEntity);
            quadInScene = false;
        }
        if (quadEntity) {
            engine->destroy(quadEntity);
            utils::EntityManager::get().destroy(quadEntity);
            quadEntity = {};
        }
        if (imageTexture != nullptr) {
            engine->destroy(imageTexture);
            imageTexture = nullptr;
        }
        if (materialInstance != nullptr) {
            engine->destroy(materialInstance);
            materialInstance = nullptr;
        }
        if (vertexBuffer != nullptr) {
            engine->destroy(vertexBuffer);
            vertexBuffer = nullptr;
        }
        if (indexBuffer != nullptr) {
            engine->destroy(indexBuffer);
            indexBuffer = nullptr;
        }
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
    windowHost.detachAndDestroy();
    log("Window closed cleanly");
}
