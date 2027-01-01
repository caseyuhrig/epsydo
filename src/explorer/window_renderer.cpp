#include "explorer/window_renderer.hpp"
#include "explorer/explorer_window.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// =============================================================================
// Scene mode switching, double-slot SwapChain rendering, and Explorer UI upload
// =============================================================================

bool WindowRenderer::hasImageFavoriteStar() const {
    return !win_.thumbnailMode && !win_.showingEmptyMessage && win_.hasLoadedImage &&
           !win_.currentFilePath.empty() && win_.favorites.contains(win_.currentFilePath);
}

void WindowRenderer::appendImageFavoriteStar(
        const int fbWidth, const int fbHeight, const int uiW, const int uiH,
        std::vector<UiVertex>& vertices, std::vector<uint32_t>& indices) const {
    if (!hasImageFavoriteStar() || fbWidth <= 0 || fbHeight <= 0 || uiW <= 0 || uiH <= 0) return;

    const float vpW = static_cast<float>(uiW);
    const float vpH = static_cast<float>(uiH);
    float imgW = vpW;
    float imgH = vpH;
    float imgRight = vpW;
    float imgTop = 0.0f;

    if (!win_.useMonitorBackdropWindow() && win_.effectiveImageWidth() > 0 && win_.effectiveImageHeight() > 0) {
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

    UiMeshBuilder mb(uiW, uiH, vertices, indices);
    mb.star(x0, y0, x1, y1);
}

void WindowRenderer::applyExplorerRoundedCorners() {
    const bool wantRound = win_.thumbnailMode && !win_.explorerMaximized;
    win_.windowHost.setRoundedCorners(0, wantRound);
    win_.windowHost.setRoundedCorners(1, wantRound);
}

void WindowRenderer::applyBackgroundClearColors() {
    const bool pureBlack = !win_.thumbnailMode && !win_.showingEmptyMessage && win_.blackBackground;
    if (pureBlack) {
        win_.imageQuad.setBackgroundColor(0.0f, 0.0f, 0.0f);
    } else {
        win_.imageQuad.setBackgroundColor(CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR);
    }
    if (win_.thumbArray.hasMaterial()) {
        auto srgbToLinearExact = [](const float s) -> float {
            return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
        };
        win_.thumbArray.setBackgroundColor(
                srgbToLinearExact(win_.theme.contentBg.rf()),
                srgbToLinearExact(win_.theme.contentBg.gf()),
                srgbToLinearExact(win_.theme.contentBg.bf()));
    }
    win_.thumbCache.setBackdropRgb(win_.theme.contentBg.r, win_.theme.contentBg.g, win_.theme.contentBg.b);

    if (win_.thumbnailMode) {
        win_.surface.setClearColor(
                win_.theme.contentBg.rf(),
                win_.theme.contentBg.gf(),
                win_.theme.contentBg.bf(),
                1.0f);
    } else if (pureBlack) {
        win_.surface.setClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    } else {
        win_.surface.setClearColor(CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f);
    }
}

void WindowRenderer::setSceneMode(const bool showThumbnails) {
    if (showThumbnails) {
        win_.imageQuad.hide(win_.surface.scene);
        win_.thumbArray.show(win_.surface.scene);
        win_.surface.showUiMesh();
    } else {
        win_.thumbArray.hide(win_.surface.scene);
        win_.surface.hideUiMesh();
        if (win_.overlays.anyVisible(win_) || hasImageFavoriteStar()) {
            win_.uiDirty = true;
        }
        if (win_.hasLoadedImage || win_.showingEmptyMessage) {
            win_.imageQuad.show(win_.surface.scene);
        }
    }
    applyExplorerRoundedCorners();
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
        win_.surface.setSlotViewport(slot, 0, 0, fbWidth, fbHeight);
        win_.nav.prepareExplorerStateAndRegions(fbWidth, fbHeight);
        win_.thumbGrid.scheduleVisible(fbWidth, fbHeight);
        win_.thumbGrid.rebuildMesh(fbWidth, fbHeight);
        rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
        return;
    }

    if (win_.useMonitorBackdropWindow()) {
        int vpLeft = 0, vpTop = 0, vpW = fbWidth, vpH = fbHeight;
        win_.imageView.activeViewportSize(fbWidth, fbHeight, vpLeft, vpTop, vpW, vpH);
        const int vpBottom = std::max(0, fbHeight - (vpTop + vpH));
        win_.surface.setSlotViewport(slot, vpLeft, vpBottom, vpW, vpH);
        win_.imageView.applyQuadTransform(vpW, vpH);
        if (win_.overlays.anyVisible(win_) || hasImageFavoriteStar() || win_.surface.uiMesh.visibleInScene) {
            rebuildExplorerUiMesh(fbWidth, fbHeight);
        }
        return;
    }

    win_.surface.setSlotViewport(slot, 0, 0, fbWidth, fbHeight);
    win_.imageView.applyQuadTransform(fbWidth, fbHeight);
    if (win_.overlays.anyVisible(win_) || hasImageFavoriteStar() || win_.surface.uiMesh.visibleInScene) {
        rebuildExplorerUiMesh(fbWidth, fbHeight);
    }
}

bool WindowRenderer::renderSlot(WindowSlot& slot, const bool waitForPresent, const bool revealIfFirst) {
    if (slot.window == nullptr || win_.surface.engine == nullptr || slot.renderer == nullptr) {
        return false;
    }
    if (glfwGetWindowAttrib(slot.window, GLFW_ICONIFIED) == GLFW_TRUE) return false;

    int fbWidth = 0;
    int fbHeight = 0;
    win_.windowHost.getClientSize(slot.index, fbWidth, fbHeight);
    if (fbWidth <= 0 || fbHeight <= 0) return false;

    // Proactively recreate the Vulkan SwapChain BEFORE rendering whenever the HWND size changed.
    bool swapChainResized = false;
    if (!win_.surface.ensureSwapChainSized(slot, fbWidth, fbHeight, win_.windowHost, swapChainResized)) {
        return false;
    }

    if (win_.runtime != nullptr && win_.surface.isUiFontBindingStale(win_.runtime->gfx, win_.currentDpiScale())) {
        win_.uiDirty = true;
    }

    // Refresh HUD content before UI mesh emission so HUD changes show up on this exact frame.
    win_.imageView.updateHudOverlay();

    const bool hasImageUi = !win_.thumbnailMode &&
            (win_.overlays.anyVisible(win_) || hasImageFavoriteStar() || win_.surface.uiMesh.visibleInScene);

    if (fbWidth != slot.viewportWidth || fbHeight != slot.viewportHeight) {
        updateSlotLayout(slot, fbWidth, fbHeight);
    } else {
        if (win_.thumbnailMode && (win_.thumbGridDirty || win_.thumbQueueDirty || win_.uiDirty)) {
            win_.nav.prepareExplorerStateAndRegions(fbWidth, fbHeight);
            if (win_.thumbQueueDirty) win_.thumbGrid.scheduleVisible(fbWidth, fbHeight);
            if (win_.thumbGridDirty) win_.thumbGrid.rebuildMesh(fbWidth, fbHeight);
            if (win_.uiDirty) rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
        } else if (hasImageUi && win_.uiDirty) {
            rebuildExplorerUiMesh(fbWidth, fbHeight);
        }
    }

    const bool mustPresent = waitForPresent || swapChainResized;
    if (!win_.surface.presentSlot(slot, mustPresent)) {
        win_.needsRender = true;
        return false;
    }
    win_.needsRender = false;
    win_.lastPresentedWidth = fbWidth;
    win_.lastPresentedHeight = fbHeight;
    win_.resizePendingPresent = false;

    bool flushed = false;
    if (mustPresent || (revealIfFirst && !win_.shown)) {
        win_.surface.flushAndWait();
        flushed = true;
    }
    if (revealIfFirst && !win_.shown) {
        win_.windowHost.revealFirstWindow(slot.index);
        win_.shown = true;
        // Present once more directly into the now-visible HWND so Windows DWM unconditionally
        // latches the Vulkan swapchain surface on Frame 1.
        if (win_.surface.presentSlot(slot, /*mustPresent=*/true)) {
            win_.surface.flushAndWait();
            flushed = true;
        }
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
    if (!win_.thumbnailMode && (win_.overlays.anyVisible(win_) || hasImageFavoriteStar())) {
        win_.uiDirty = true;
    }
    bool flushed = renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false);

    win_.windowHost.swapVisibleSlots(front.index, back.index);
    win_.surface.activeSlot = 1 - win_.surface.activeSlot;
    // Present once more directly into the now-visible HWND so Windows DWM unconditionally
    // latches the Vulkan swapchain surface (presents while WS_VISIBLE==0 can be ignored by DWM).
    if (renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false)) {
        flushed = true;
    }
    return flushed;
}

void WindowRenderer::syncUiFontTextureIfNeeded() {
    if (win_.runtime == nullptr) return;
    win_.surface.syncUiFontTexture(win_.runtime->gfx, win_.currentDpiScale());
}

void WindowRenderer::ensureUiResourcesInitialized() {
    if (win_.surface.engine == nullptr || win_.runtime == nullptr) return;
    const float dpi = win_.currentDpiScale();
    win_.runtime->ensureUiSharedInitialized(dpi);
    if (win_.surface.uiMaterialInstance == nullptr) {
        win_.theme = Theme::fromSystem();
    }
    win_.surface.ensureUiMaterialInitialized(win_.runtime->gfx, dpi);
    win_.nav.ensureNavTreeLoaded();
}

void WindowRenderer::rebuildExplorerUiMesh(const int fbWidth, const int fbHeight, const bool alreadyPrepared) {
    if (win_.surface.engine == nullptr || win_.surface.scene == nullptr) return;
    const bool showImageStar = hasImageFavoriteStar();
    if (!win_.thumbnailMode && !win_.overlays.anyVisible(win_) && !showImageStar) {
        win_.surface.hideUiMesh();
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
            win_.renderExplorerUi(fbWidth, fbHeight, uiFont, vertices, indices);
        } else if (showImageStar) {
            appendImageFavoriteStar(fbWidth, fbHeight, uiW, uiH, vertices, indices);
        }
        win_.overlays.appendMeshes(win_, uiOffX, uiOffY, uiW, uiH, dpi, uiFont, vertices, indices);
        if (uiFont.atlasGeneration() == genBefore) {
            break;
        }
    }
    syncUiFontTextureIfNeeded();

    win_.surface.uploadUiMesh(std::move(vertices), std::move(indices));
    win_.uiDirty = false;
}
