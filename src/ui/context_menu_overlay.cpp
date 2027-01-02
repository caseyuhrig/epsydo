#include "ui/context_menu_overlay.hpp"
#include "ui/ui_input_types.hpp"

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
    if (action == ui_input::kPress || action == ui_input::kRepeat) {
        UiMenuKey mk = UiMenuKey::None;
        switch (key) {
            case ui_input::kKeyUp: mk = UiMenuKey::Up; break;
            case ui_input::kKeyDown: mk = UiMenuKey::Down; break;
            case ui_input::kKeyLeft: mk = UiMenuKey::Left; break;
            case ui_input::kKeyRight: mk = UiMenuKey::Right; break;
            case ui_input::kKeyEnter:
            case ui_input::kKeyKpEnter: mk = UiMenuKey::Enter; break;
            case ui_input::kKeyEscape: mk = UiMenuKey::Escape; break;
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
    if (button == ui_input::kMouseRight) {
        // Let WM_CONTEXTMENU open a fresh menu at the new click location.
        return true;
    }
    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    const UiMenu::ClickResult res = menu_.onMouseButton(
            static_cast<float>(cx - uiOffX),
            static_cast<float>(cy - uiOffY),
            button == ui_input::kMouseLeft,
            action == ui_input::kPress,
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
