#pragma once

#include "ui/context_menu_overlay.hpp"
#include "ui/modal_overlay.hpp"
#include "ui/toast_overlay.hpp"

#include <array>
#include <cstdint>
#include <vector>

// Owns and dispatches the window's non-blocking popup overlays in Z-order:
// bottom-to-top render (Toast -> ContextMenu -> Modal), top-to-bottom input (Modal -> ContextMenu -> Toast).
class UiOverlayStack {
public:
    ToastOverlay toast;
    ContextMenuOverlay contextMenu;
    ModalOverlay modal;

    bool anyVisible(const IUiWindowHost& host) const;
    bool wantsClientHitTest(const IUiWindowHost& host, int cx, int cy) const;
    bool blocksCursorAutoHide(const IUiWindowHost& host) const;
    bool blocksHoverPreview(const IUiWindowHost& host) const;

    bool dispatchKey(IUiWindowHost& host, int key, int scancode, int action, int mods);
    bool dispatchChar(IUiWindowHost& host, unsigned int codepoint);
    bool dispatchMouseButton(IUiWindowHost& host, int button, int action, int mods, double cx, double cy);
    bool dispatchCursorPos(IUiWindowHost& host, double cx, double cy);
    bool dispatchScroll(IUiWindowHost& host, double xoffset, double yoffset);

    void clearLayouts();
    void appendMeshes(
            IUiWindowHost& host,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices);

private:
    std::array<UiOverlay*, 3> layersTopToBottom() { return {&modal, &contextMenu, &toast}; }
    std::array<const UiOverlay*, 3> layersTopToBottom() const { return {&modal, &contextMenu, &toast}; }
    std::array<UiOverlay*, 3> layersBottomToTop() { return {&toast, &contextMenu, &modal}; }
};
