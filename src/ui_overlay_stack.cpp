#include "ui_overlay_stack.hpp"

bool UiOverlayStack::anyVisible(const ExplorerWindow& app) const {
    for (const UiOverlay* layer : layers()) {
        if (layer->isVisible(app)) return true;
    }
    return false;
}

bool UiOverlayStack::wantsClientHitTest(const ExplorerWindow& app, const int cx, const int cy) const {
    for (const UiOverlay* layer : layers()) {
        if (layer->wantsClientHitTest(app, cx, cy)) return true;
    }
    return false;
}

bool UiOverlayStack::blocksCursorAutoHide(const ExplorerWindow& app) const {
    for (const UiOverlay* layer : layers()) {
        if (layer->blocksCursorAutoHide(app)) return true;
    }
    return false;
}

bool UiOverlayStack::blocksHoverPreview(const ExplorerWindow& app) const {
    for (const UiOverlay* layer : layers()) {
        if (layer->blocksHoverPreview(app)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchKey(
        ExplorerWindow& app, const int key, const int scancode, const int action, const int mods) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onKey(app, key, scancode, action, mods)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchChar(ExplorerWindow& app, const unsigned int codepoint) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onChar(app, codepoint)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchMouseButton(
        ExplorerWindow& app, const int button, const int action, const int mods, const double cx, const double cy) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onMouseButton(app, button, action, mods, cx, cy)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchCursorPos(ExplorerWindow& app, const double cx, const double cy) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onCursorPos(app, cx, cy)) return true;
    }
    return false;
}

bool UiOverlayStack::dispatchScroll(ExplorerWindow& app, const double xoffset, const double yoffset) {
    const auto list = layers();
    for (auto it = list.rbegin(); it != list.rend(); ++it) {
        if ((*it)->onScroll(app, xoffset, yoffset)) return true;
    }
    return false;
}

void UiOverlayStack::clearLayouts() {
    for (UiOverlay* layer : layers()) {
        layer->clearLayout();
    }
}

void UiOverlayStack::appendMeshes(
        ExplorerWindow& app,
        const int uiOffX, const int uiOffY, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    for (UiOverlay* layer : layers()) {
        layer->appendMesh(app, uiOffX, uiOffY, uiW, uiH, dpi, font, vertices, indices);
    }
}
