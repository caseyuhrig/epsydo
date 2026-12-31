#include "explorer/window_renderer.hpp"
#include "explorer/explorer_window.hpp"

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

void WindowRenderer::applyExplorerRoundedCorners() {
    const bool wantRound = win_.thumbnailMode && !win_.explorerMaximized;
    win_.windowHost.setRoundedCorners(0, wantRound);
    win_.windowHost.setRoundedCorners(1, wantRound);
}

void WindowRenderer::applyBackgroundClearColors() {
    const bool pureBlack = !win_.thumbnailMode && !win_.showingEmptyMessage && win_.blackBackground;
    if (win_.materialInstance != nullptr) {
        win_.materialInstance->setParameter("background",
                pureBlack ? float3{0.0f, 0.0f, 0.0f} : float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
    }
    if (win_.thumbMaterialInstance != nullptr) {
        auto srgbToLinearExact = [](const float s) -> float {
            return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
        };
        const float cr = srgbToLinearExact(win_.explorerTheme.contentBg.rf());
        const float cg = srgbToLinearExact(win_.explorerTheme.contentBg.gf());
        const float cb = srgbToLinearExact(win_.explorerTheme.contentBg.bf());
        win_.thumbMaterialInstance->setParameter("background", float3{cr, cg, cb});
    }
    win_.thumbCache.setBackdropRgb(win_.explorerTheme.contentBg.r, win_.explorerTheme.contentBg.g, win_.explorerTheme.contentBg.b);

    filament::Renderer::ClearOptions clear;
    if (win_.thumbnailMode) {
        clear.clearColor = {
            win_.explorerTheme.contentBg.rf(),
            win_.explorerTheme.contentBg.gf(),
            win_.explorerTheme.contentBg.bf(),
            1.0f
        };
    } else {
        clear.clearColor = pureBlack
                ? filament::math::float4{0.0f, 0.0f, 0.0f, 1.0f}
                : filament::math::float4{CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f};
    }
    clear.clear = true;
    for (WindowSlot& slot : win_.slots) {
        if (slot.renderer != nullptr) {
            slot.renderer->setClearOptions(clear);
        }
    }
}

void WindowRenderer::setSceneMode(const bool showThumbnails) {
    if (showThumbnails) {
        if (win_.quadInScene && win_.scene != nullptr) {
            win_.scene->remove(win_.quadEntity);
            win_.quadInScene = false;
        }
        win_.thumbGridMesh.show(win_.scene);
        win_.uiMesh.show(win_.scene);
    } else {
        win_.thumbGridMesh.hide(win_.scene);
        win_.uiMesh.hide(win_.scene);
        if (win_.overlays.anyVisible(win_)) {
            win_.uiDirty = true;
        }
        if ((win_.hasLoadedImage || win_.showingEmptyMessage) && !win_.quadInScene) {
            win_.scene->addEntity(win_.quadEntity);
            win_.quadInScene = true;
        }
    }
    applyExplorerRoundedCorners();
}

void WindowRenderer::rebuildStarOverlayMesh(const int fbWidth, const int fbHeight) {
    if (win_.starMaterialInstance == nullptr || win_.engine == nullptr || win_.scene == nullptr) {
        win_.starDirty = false;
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

    if (win_.thumbnailMode) {
        if (!win_.thumbFiles.empty() && !win_.favorites.empty() && fbWidth > 0 && fbHeight > 0) {
            const ThumbGridMetrics m = win_.thumbGrid.computeMetrics(fbWidth, fbHeight);
            const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;
            int firstRow = 0, lastRow = -1;
            m.visibleRowRange(win_.thumbScrollY, pad, firstRow, lastRow);
            const float starSize = std::clamp(static_cast<float>(win_.thumbLayout.cellSize) * 0.14f, 18.0f, 30.0f);
            const float margin = 6.0f;
            const float vpW = static_cast<float>(m.fbWidth);
            const float vpH = static_cast<float>(m.fbHeight);
            const float gridTop = static_cast<float>(m.gridY);
            const float gridBot = static_cast<float>(m.gridY + m.gridH);

            for (int row = firstRow; row <= lastRow; row++) {
                size_t rowStart = 0, rowEnd = 0;
                m.rowRange(row, win_.thumbFiles.size(), rowStart, rowEnd);
                for (size_t idx = rowStart; idx < rowEnd; idx++) {
                    if (win_.isThumbDirectory(idx)) continue;
                    if (!win_.favorites.contains(win_.thumbFiles[idx])) continue;
                    const ThumbTileBox box = m.tileAt(idx, win_.thumbLayout.cellSize, pad);
                    const float cellY = static_cast<float>(m.gridY) + box.y - static_cast<float>(win_.thumbScrollY);
                    const float x1 = box.x + box.w - margin;
                    const float x0 = x1 - starSize;
                    const float y0 = cellY + margin;
                    const float y1 = y0 + starSize;
                    if (y0 < gridTop || y1 > gridBot) continue;
                    appendStar(x0, y0, x1, y1, vpW, vpH);
                }
            }
        }
    } else if (!win_.showingEmptyMessage && win_.hasLoadedImage && !win_.currentFilePath.empty() &&
               win_.favorites.contains(win_.currentFilePath) && fbWidth > 0 && fbHeight > 0) {
        float vpW = static_cast<float>(fbWidth);
        float vpH = static_cast<float>(fbHeight);
        float imgW = vpW;
        float imgH = vpH;
        float imgRight = vpW;
        float imgTop = 0.0f;

        if (win_.useMonitorBackdropWindow()) {
            int vl = 0, vt = 0, vw = fbWidth, vh = fbHeight;
            win_.imageView.activeViewportSize(fbWidth, fbHeight, vl, vt, vw, vh);
            vpW = static_cast<float>(std::max(1, vw));
            vpH = static_cast<float>(std::max(1, vh));
            imgW = vpW;
            imgH = vpH;
            imgRight = vpW;
            imgTop = 0.0f;
        } else if (win_.effectiveImageWidth() > 0 && win_.effectiveImageHeight() > 0) {
            const double windowAspect = static_cast<double>(fbWidth) / static_cast<double>(fbHeight);
            const double imageAspect = static_cast<double>(win_.effectiveImageWidth()) / static_cast<double>(win_.effectiveImageHeight());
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

    win_.starMesh.upload(win_.engine, win_.scene, win_.starMaterialInstance,
            std::move(vertices), std::move(indices),
            configureQuadVertex,
            /*priority=*/5, /*cull=*/false,
            /*minVertexCapacity=*/16, /*minIndexCapacity=*/24);

    win_.starDirty = false;
}

void WindowRenderer::updateSlotLayout(WindowSlot& slot, const int explicitWidth, const int explicitHeight) {
    if (slot.window == nullptr || slot.view == nullptr) return;
    int fbWidth = explicitWidth;
    int fbHeight = explicitHeight;
    if (fbWidth <= 0 || fbHeight <= 0) {
        win_.windowHost.getClientSize(slot.index, fbWidth, fbHeight);
        if (fbWidth <= 0 || fbHeight <= 0) {
            glfwGetFramebufferSize(slot.window, &fbWidth, &fbHeight);
        }
    }
    if (fbWidth <= 0 || fbHeight <= 0) return;

    slot.viewportWidth = fbWidth;
    slot.viewportHeight = fbHeight;

    if (win_.thumbnailMode) {
        slot.view->setViewport({0, 0, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)});
        win_.nav.prepareExplorerStateAndRegions(fbWidth, fbHeight);
        win_.thumbGrid.scheduleVisible(fbWidth, fbHeight);
        win_.thumbGrid.rebuildMesh(fbWidth, fbHeight);
        rebuildStarOverlayMesh(fbWidth, fbHeight);
        rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
        return;
    }

    if (win_.useMonitorBackdropWindow()) {
        int vpLeft = 0, vpTop = 0, vpW = fbWidth, vpH = fbHeight;
        win_.imageView.activeViewportSize(fbWidth, fbHeight, vpLeft, vpTop, vpW, vpH);
        const int vpBottom = std::max(0, fbHeight - (vpTop + vpH));
        slot.view->setViewport({vpLeft, vpBottom,
                static_cast<uint32_t>(vpW), static_cast<uint32_t>(vpH)});
        win_.imageView.applyQuadTransform(vpW, vpH);
        rebuildStarOverlayMesh(fbWidth, fbHeight);
        return;
    }

    slot.view->setViewport({0, 0, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)});
    win_.imageView.applyQuadTransform(fbWidth, fbHeight);
    rebuildStarOverlayMesh(fbWidth, fbHeight);
}

bool WindowRenderer::renderSlot(WindowSlot& slot, const bool waitForPresent, const bool revealIfFirst) {
    if (slot.window == nullptr || win_.engine == nullptr || slot.renderer == nullptr) {
        return false;
    }
    if (glfwGetWindowAttrib(slot.window, GLFW_ICONIFIED) == GLFW_TRUE) return false;

    int fbWidth = 0;
    int fbHeight = 0;
    win_.windowHost.getClientSize(slot.index, fbWidth, fbHeight);
    if (fbWidth <= 0 || fbHeight <= 0) return false;

    // Proactively recreate the Vulkan SwapChain BEFORE rendering whenever the HWND size changed.
    // Without this, Filament renders the first frame at the new viewport into the old swapchain size
    // (shifting vertically by oldH - newH and stretching), then rebuilds on VK_SUBOPTIMAL_KHR
    // and visibly jumps on the following frame.
    const bool swapChainResized =
            (slot.swapChain == nullptr || fbWidth != slot.swapChainWidth || fbHeight != slot.swapChainHeight);
    if (swapChainResized) {
        if (slot.swapChain != nullptr) {
            win_.engine->flushAndWait();
            win_.engine->destroy(slot.swapChain);
            slot.swapChain = nullptr;
        }
        slot.swapChain = win_.engine->createSwapChain(win_.windowHost.nativeSwapChainHandle(slot.window));
        if (slot.swapChain == nullptr) return false;
        slot.swapChainWidth = fbWidth;
        slot.swapChainHeight = fbHeight;
    }

    if (win_.uiMesh.visibleInScene && win_.shared != nullptr) {
        const int curDpiKey = SharedRuntime::quantizeUiDpi(win_.currentDpiScale());
        if (curDpiKey != win_.boundUiFontDpiKey) {
            win_.uiDirty = true;
        } else if (const auto it = win_.shared->uiFontsByDpi.find(curDpiKey); it != win_.shared->uiFontsByDpi.end()) {
            if (it->second.texture != win_.boundUiFontTexture || it->second.uploadedGen != win_.boundUiFontGen) {
                win_.uiDirty = true;
            }
        }
    }

    if (fbWidth != slot.viewportWidth || fbHeight != slot.viewportHeight) {
        updateSlotLayout(slot, fbWidth, fbHeight);
        if (!win_.thumbnailMode && (win_.overlays.anyVisible(win_) || win_.uiMesh.visibleInScene)) {
            rebuildExplorerUiMesh(fbWidth, fbHeight);
        }
    } else {
        if (win_.thumbnailMode && (win_.thumbGridDirty || win_.thumbQueueDirty || win_.uiDirty)) {
            win_.nav.prepareExplorerStateAndRegions(fbWidth, fbHeight);
            if (win_.thumbQueueDirty) win_.thumbGrid.scheduleVisible(fbWidth, fbHeight);
            if (win_.thumbGridDirty) win_.thumbGrid.rebuildMesh(fbWidth, fbHeight);
            if (win_.uiDirty) rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
        } else if (!win_.thumbnailMode && (win_.overlays.anyVisible(win_) || win_.uiMesh.visibleInScene) && win_.uiDirty) {
            rebuildExplorerUiMesh(fbWidth, fbHeight);
        }
        if (win_.starDirty) {
            rebuildStarOverlayMesh(fbWidth, fbHeight);
        }
    }

    int hudVpW = fbWidth;
    int hudVpH = fbHeight;
    if (!win_.thumbnailMode && win_.useMonitorBackdropWindow()) {
        int vl = 0, vt = 0;
        win_.imageView.activeViewportSize(fbWidth, fbHeight, vl, vt, hudVpW, hudVpH);
    }
    win_.imageView.updateHudOverlay(hudVpW, hudVpH);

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
            win_.engine->flushAndWait();
        }
    }
    if (!presented) {
        win_.needsRender = true;
        return false;
    }
    win_.needsRender = false;
    win_.lastPresentedWidth = fbWidth;
    win_.lastPresentedHeight = fbHeight;
    win_.resizePendingPresent = false;

    bool flushed = false;
    if (mustPresent || (revealIfFirst && !win_.shown)) {
        win_.engine->flushAndWait();
        flushed = true;
    }
    if (revealIfFirst && !win_.shown) {
        win_.windowHost.revealFirstWindow(slot.index);
        win_.shown = true;
    }
    return flushed;
}

bool WindowRenderer::swapToStandby(const WindowRect& targetRect, const std::optional<PixelRect>& targetClip) {
    WindowSlot& front = win_.active();
    WindowSlot& back = win_.standby();

    win_.windowHost.moveAndResizeSlot(back.index, targetRect, /*isHidden=*/true, win_.suppressResizeRender);
    if (targetClip.has_value()) {
        win_.windowHost.applyClipRegion(back.index, *targetClip, false);
    } else {
        win_.windowHost.clearClipRegion(back.index, false);
    }
    updateSlotLayout(back, targetRect.width, targetRect.height);
    if (!win_.thumbnailMode && win_.overlays.anyVisible(win_)) {
        win_.uiDirty = true;
    }
    bool flushed = renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false);

    win_.windowHost.swapVisibleSlots(front.index, back.index);
    win_.activeSlot = 1 - win_.activeSlot;
    // Present once more directly into the now-visible HWND so Windows DWM unconditionally
    // latches the Vulkan swapchain surface (presents while WS_VISIBLE==0 can be ignored by DWM).
    if (renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false)) {
        flushed = true;
    }
    return flushed;
}

void WindowRenderer::syncUiFontTextureIfNeeded() {
    if (win_.shared == nullptr) return;
    const float dpi = win_.currentDpiScale();
    const int dpiKey = SharedRuntime::quantizeUiDpi(dpi);
    SharedRuntime::DpiFontEntry& entry = win_.shared->getOrCreateUiFont(dpi);
    if (win_.uiMaterialInstance != nullptr && entry.texture != nullptr &&
        (win_.boundUiFontDpiKey != dpiKey || win_.boundUiFontTexture != entry.texture)) {
        filament::TextureSampler sampler(
                filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        win_.uiMaterialInstance->setParameter("fontAtlas", entry.texture, sampler);
        win_.boundUiFontDpiKey = dpiKey;
        win_.boundUiFontTexture = entry.texture;
    }
    win_.boundUiFontGen = entry.uploadedGen;
}

void WindowRenderer::ensureUiResourcesInitialized() {
    if (win_.engine == nullptr || win_.shared == nullptr) return;
    const float dpi = win_.currentDpiScale();
    win_.shared->ensureUiSharedInitialized(dpi);
    if (win_.uiMaterialInstance == nullptr) {
        win_.explorerTheme = Theme::fromSystem();
        win_.uiMaterialInstance = win_.shared->uiMaterial->createInstance();
        filament::TextureSampler sampler(
                filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        win_.uiMaterialInstance->setParameter("iconAtlas", win_.shared->uiIconArrayTexture, sampler);
        win_.boundUiFontDpiKey = 0;
        win_.boundUiFontTexture = nullptr;
        win_.boundUiFontGen = 0;
    }
    syncUiFontTextureIfNeeded();
    win_.nav.ensureNavTreeLoaded();
}

void WindowRenderer::rebuildExplorerUiMesh(const int fbWidth, const int fbHeight, const bool alreadyPrepared) {
    if (win_.engine == nullptr || win_.scene == nullptr) return;
    if (!win_.thumbnailMode && !win_.overlays.anyVisible(win_)) {
        win_.uiMesh.hide(win_.scene);
        win_.overlays.clearLayouts();
        win_.modals.clearLayout();
        win_.uiDirty = false;
        return;
    }
    ensureUiResourcesInitialized();

    const float dpi = win_.currentDpiScale();
    int uiOffX = 0, uiOffY = 0, uiW = fbWidth, uiH = fbHeight;
    if (!win_.thumbnailMode && win_.useMonitorBackdropWindow()) {
        win_.imageView.activeViewportSize(fbWidth, fbHeight, uiOffX, uiOffY, uiW, uiH);
    }

    UiFontAtlas& uiFont = win_.uiFontForWindow();
    std::vector<UiVertex> vertices;
    std::vector<uint32_t> indices;

    // If building the UI mesh rasterizes a new glyph/icon, Cobbletext repacks the entire atlas
    // (changing UVs of glyphs emitted earlier in the same pass). Re-emit once when atlasGeneration
    // advances so every vertex UV is guaranteed to match the uploaded atlas texture on Frame 1.
    for (int pass = 0; pass < 2; pass++) {
        const uint64_t genBefore = uiFont.atlasGeneration();
        vertices.clear();
        indices.clear();
        if (win_.thumbnailMode) {
            if (pass == 0 && !alreadyPrepared) {
                win_.nav.prepareExplorerStateAndRegions(fbWidth, fbHeight);
            }
            win_.explorerState.visibleCaptions = win_.currentVisibleCaptions;
            win_.explorerState.visibleTvOverlays = win_.currentVisibleTvOverlays;
            win_.explorerState.visibleSelectedTiles = win_.currentSelectedTiles;
            buildExplorerUiMesh(win_.explorerRegions, win_.explorerTheme, win_.explorerState, uiFont, vertices, indices);
        }
        win_.overlays.appendMeshes(win_, uiOffX, uiOffY, uiW, uiH, dpi, uiFont, vertices, indices);
        if (uiFont.atlasGeneration() == genBefore) {
            break;
        }
    }
    syncUiFontTextureIfNeeded();

    win_.uiMesh.upload(win_.engine, win_.scene, win_.uiMaterialInstance,
            std::move(vertices), std::move(indices),
            configureUiVertex,
            /*priority=*/6, /*cull=*/false,
            /*minVertexCapacity=*/16384, /*minIndexCapacity=*/24576);
    win_.uiDirty = false;
}
