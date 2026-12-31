#pragma once

#include "context_menu_overlay.hpp"
#include "modal_overlay.hpp"
#include "toast_overlay.hpp"
#include "ui_overlay.hpp"

#include <array>
#include <cstdint>
#include <vector>

// Ordered stack owning all popup overlays for a window.
class UiOverlayStack {
public:
    ToastOverlay toast;
    ContextMenuOverlay contextMenu;
    ModalOverlay modal;

    bool anyVisible(const ExplorerWindow& app) const;
    bool wantsClientHitTest(const ExplorerWindow& app, int cx, int cy) const;
    bool blocksCursorAutoHide(const ExplorerWindow& app) const;
    bool blocksHoverPreview(const ExplorerWindow& app) const;

    bool dispatchKey(ExplorerWindow& app, int key, int scancode, int action, int mods);
    bool dispatchChar(ExplorerWindow& app, unsigned int codepoint);
    bool dispatchMouseButton(ExplorerWindow& app, int button, int action, int mods, double cx, double cy);
    bool dispatchCursorPos(ExplorerWindow& app, double cx, double cy);
    bool dispatchScroll(ExplorerWindow& app, double xoffset, double yoffset);

    void clearLayouts();
    void appendMeshes(
            ExplorerWindow& app,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices);

private:
    // Ordered bottom-to-top for rendering; iterated in reverse for top-down input routing.
    std::array<UiOverlay*, 3> layers() { return {&toast, &contextMenu, &modal}; }
    std::array<const UiOverlay*, 3> layers() const { return {&toast, &contextMenu, &modal}; }
};
