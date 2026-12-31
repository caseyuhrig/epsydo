#pragma once

#include "ui/context_menu_overlay.hpp"
#include "ui/dropdown_overlay.hpp"
#include "ui/modal_overlay.hpp"
#include "ui/toast_overlay.hpp"

#include <array>
#include <cstdint>
#include <vector>

// Owns and dispatches the window's non-blocking popup overlays in Z-order:
// bottom-to-top render (Toast -> Dropdown -> ContextMenu -> Modal),
// top-to-bottom input (Modal -> ContextMenu -> Dropdown -> Toast).
class UiOverlayStack : public IUiOverlayStack {
public:
    ToastOverlay toast;
    DropdownOverlay dropdown;
    ContextMenuOverlay contextMenu;
    ModalOverlay modal;

    bool anyVisible(const IUiWindowHost& host) const;
    bool wantsClientHitTest(const IUiWindowHost& host, int cx, int cy) const;
    bool blocksCursorAutoHide(const IUiWindowHost& host) const;
    bool blocksHoverPreview(const IUiWindowHost& host) const;

    bool dispatchKey(IUiWindowHost& host, int key, int scancode, int action, int mods) override;
    bool dispatchChar(IUiWindowHost& host, unsigned int codepoint) override;
    bool dispatchMouseButton(IUiWindowHost& host, int button, int action, int mods, double cx, double cy) override;
    bool dispatchCursorPos(IUiWindowHost& host, double cx, double cy) override;
    bool dispatchScroll(IUiWindowHost& host, double xoffset, double yoffset) override;

    void clearLayouts();
    void appendMeshes(
            IUiWindowHost& host,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices);

private:
    std::array<UiOverlay*, 4> layersTopToBottom() { return {&modal, &contextMenu, &dropdown, &toast}; }
    std::array<const UiOverlay*, 4> layersTopToBottom() const { return {&modal, &contextMenu, &dropdown, &toast}; }
    std::array<UiOverlay*, 4> layersBottomToTop() { return {&toast, &dropdown, &contextMenu, &modal}; }
};
