#include "ui/context_menu_overlay.hpp"

#include <GLFW/glfw3.h>

#include <utility>

void ContextMenuOverlay::open(
        UiMenuModel model,
        const float anchorX, const float anchorY,
        std::vector<std::filesystem::path> targetPaths,
        std::filesystem::path folderTarget,
        const bool singleIsFolder,
        const bool fromNavOrBreadcrumb) {
    paths_ = std::move(targetPaths);
    folderTarget_ = std::move(folderTarget);
    singleIsFolder_ = singleIsFolder;
    fromNavOrBreadcrumb_ = fromNavOrBreadcrumb;
    menu_.open(std::move(model), anchorX, anchorY);
}

void ContextMenuOverlay::layout(const int uiW, const int uiH, const float dpi, UiFontAtlas& font) {
    menu_.layout(uiW, uiH, dpi, font);
}

bool ContextMenuOverlay::close() {
    const bool wasActive = menu_.isOpen() || !paths_.empty() || !folderTarget_.empty();
    menu_.close();
    paths_.clear();
    folderTarget_.clear();
    singleIsFolder_ = false;
    fromNavOrBreadcrumb_ = false;
    return wasActive;
}

bool ContextMenuOverlay::wantsClientHitTest(const IUiWindowHost& host, const int cx, const int cy) const {
    if (!menu_.isOpen()) return false;
    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    return menu_.hitTestAnyPanel(static_cast<float>(cx - uiOffX), static_cast<float>(cy - uiOffY));
}

bool ContextMenuOverlay::onKey(
        IUiWindowHost& host, const int key, const int, const int action, const int) {
    if (!menu_.isOpen()) return false;
    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        UiMenuKey mk = UiMenuKey::None;
        switch (key) {
            case GLFW_KEY_UP: mk = UiMenuKey::Up; break;
            case GLFW_KEY_DOWN: mk = UiMenuKey::Down; break;
            case GLFW_KEY_LEFT: mk = UiMenuKey::Left; break;
            case GLFW_KEY_RIGHT: mk = UiMenuKey::Right; break;
            case GLFW_KEY_ENTER:
            case GLFW_KEY_KP_ENTER: mk = UiMenuKey::Enter; break;
            case GLFW_KEY_ESCAPE: mk = UiMenuKey::Escape; break;
            default: break;
        }
        if (mk != UiMenuKey::None) {
            int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
            host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
            const UiMenu::ClickResult res = menu_.onKey(
                    mk, uiW, uiH, host.uiDpiScale(), host.uiFontAtlas());
            if (res.invokedActionId != 0) {
                host.invokeContextMenuAction(res.invokedActionId);
            } else if (res.closed) {
                host.closeContextMenu();
            } else if (res.consumed) {
                host.markUiDirty();
            }
        }
    }
    return true;
}

bool ContextMenuOverlay::onMouseButton(
        IUiWindowHost& host, const int button, const int action, const int, const double cx, const double cy) {
    if (!menu_.isOpen()) return false;
    if (button == GLFW_MOUSE_BUTTON_RIGHT) {
        // Let WM_CONTEXTMENU open a fresh menu at the new click location.
        return true;
    }
    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    const UiMenu::ClickResult res = menu_.onMouseButton(
            static_cast<float>(cx - uiOffX),
            static_cast<float>(cy - uiOffY),
            button == GLFW_MOUSE_BUTTON_LEFT,
            action == GLFW_PRESS,
            uiW, uiH, host.uiDpiScale(), host.uiFontAtlas());
    if (res.invokedActionId != 0) {
        host.invokeContextMenuAction(res.invokedActionId);
        return true;
    }
    if (res.closed) {
        host.closeContextMenu();
        // Clicked outside the menu: dismiss it and let the click/drag proceed immediately.
        return false;
    }
    if (res.consumed) {
        host.markUiDirty();
        return true;
    }
    return false;
}

bool ContextMenuOverlay::onCursorPos(IUiWindowHost& host, const double cx, const double cy) {
    if (!menu_.isOpen()) return false;
    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    if (menu_.onMouseMove(
                static_cast<float>(cx - uiOffX),
                static_cast<float>(cy - uiOffY),
                uiW, uiH, host.uiDpiScale(), host.uiFontAtlas())) {
        host.markUiDirty();
    }
    host.setUiCursorShape(platform::CursorShape::Arrow);
    return true;
}

bool ContextMenuOverlay::onScroll(IUiWindowHost& host, const double, const double) {
    if (!menu_.isOpen()) return false;
    host.closeContextMenu();
    return true;
}

void ContextMenuOverlay::appendMesh(
        IUiWindowHost& host,
        const int, const int, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    if (!menu_.isOpen() || host.isModalActive()) return;
    UiMeshBuilder menuMb(uiW, uiH, vertices, indices);
    menu_.renderVulkan(menuMb, font, host.uiTheme(), uiW, uiH, dpi);
}
