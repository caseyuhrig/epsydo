#pragma once

#include "explorer/explorer_types.hpp"
#include "gfx/filament_window_surface.hpp"

#include <optional>

struct ExplorerWindow;

// Handles Filament scene rendering, double-slot SwapChain presentation,
// star & Explorer UI mesh upload, and window corner/backdrop styling for an ExplorerWindow.
class WindowRenderer {
public:
    explicit WindowRenderer(ExplorerWindow& win) : win_(win) {}

    void applyExplorerRoundedCorners();
    void applyBackgroundClearColors();
    void setSceneMode(bool showThumbnails);
    void updateSlotLayout(WindowSlot& slot, int explicitWidth = 0, int explicitHeight = 0);
    bool renderSlot(WindowSlot& slot, bool waitForPresent = false, bool revealIfFirst = false);
    bool swapToStandby(const WindowRect& targetRect, const std::optional<PixelRect>& targetClip);
    void syncUiFontTextureIfNeeded();
    void ensureUiResourcesInitialized();
    void rebuildExplorerUiMesh(int fbWidth, int fbHeight, bool alreadyPrepared = false);

private:
    bool hasImageFavoriteStar() const;
    void appendImageFavoriteStar(int fbWidth, int fbHeight, int uiW, int uiH,
            std::vector<UiVertex>& vertices, std::vector<uint32_t>& indices) const;

    ExplorerWindow& win_;
};
