#include "ui/ui_overlay_stack.hpp"

bool UiOverlayStack::anyVisible(const IUiWindowHost& host) const {
    for (const UiOverlay* layer : layersTopToBottom()) {
        if (layer->isVisible(host)) return true;
    }
    return false;
}

bool UiOverlayStack::wantsClientHitTest(const IUiWindowHost& host, const int cx, const int cy) const {
    for (const UiOverlay* layer : layersTopToBottom()) {
        if (layer->wantsClientHitTest(host, cx, cy)) return true;
    }
    return false;
}

bool UiOverlayStack::blocksCursorAutoHide(const IUiWindowHost& host) const {
    for (const UiOverlay* layer : layersTopToBottom()) {
        if (layer->blocksCursorAutoHide(host)) return true;
    }
    return false;
}

bool UiOverlayStack::blocksHoverPreview(const IUiWindowHost& host) const {
    for (const UiOverlay* layer : layersTopToBottom()) {
        if (layer->blocksHoverPreview(host)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchKey(
        IUiWindowHost& host, const int key, const int scancode, const int action, const int mods) {
    for (UiOverlay* layer : layersTopToBottom()) {
        if (layer->onKey(host, key, scancode, action, mods)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchChar(IUiWindowHost& host, const unsigned int codepoint) {
    for (UiOverlay* layer : layersTopToBottom()) {
        if (layer->onChar(host, codepoint)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchMouseButton(
        IUiWindowHost& host, const int button, const int action, const int mods, const double cx, const double cy) {
    for (UiOverlay* layer : layersTopToBottom()) {
        if (layer->onMouseButton(host, button, action, mods, cx, cy)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchCursorPos(IUiWindowHost& host, const double cx, const double cy) {
    for (UiOverlay* layer : layersTopToBottom()) {
        if (layer->onCursorPos(host, cx, cy)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchScroll(IUiWindowHost& host, const double xoffset, const double yoffset) {
    for (UiOverlay* layer : layersTopToBottom()) {
        if (layer->onScroll(host, xoffset, yoffset)) return true;
    }
    return false;
}

void UiOverlayStack::clearLayouts() {
    for (UiOverlay* layer : layersBottomToTop()) {
        layer->clearLayout();
    }
}

void UiOverlayStack::appendMeshes(
        IUiWindowHost& host,
        const int uiOffX, const int uiOffY, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    for (UiOverlay* layer : layersBottomToTop()) {
        layer->appendMesh(host, uiOffX, uiOffY, uiW, uiH, dpi, font, vertices, indices);
    }
}
