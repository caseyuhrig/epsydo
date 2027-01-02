#include "ui/dropdown_overlay.hpp"
#include "ui/ui_input_types.hpp"

#include <cmath>
#include <utility>

void DropdownOverlay::open(Callbacks callbacks) {
    callbacks_ = std::move(callbacks);
    open_ = true;
    layoutDirty_ = true;
    menu_.close();
}

bool DropdownOverlay::close() {
    if (!open_) return false;
    open_ = false;
    layoutDirty_ = true;
    menu_.close();
    return true;
}

void DropdownOverlay::clearLayout() {
    menu_.close();
    layoutDirty_ = true;
}

void DropdownOverlay::ensureMenuReady(const int uiW, const int uiH, const float dpi, UiFontAtlas& font) {
    if (!open_ || !callbacks_.buildMenu) return;
    if (!layoutDirty_ && menu_.isOpen() && uiW == lastW_ && uiH == lastH_ && std::abs(dpi - lastDpi_) < 0.001f) {
        return;
    }
    UiMenuModel model;
    float ax = 0.0f;
    float ay = 0.0f;
    if (!callbacks_.buildMenu(dpi, model, ax, ay) || model.items.empty()) {
        menu_.close();
    } else {
        menu_.open(std::move(model), ax, ay);
        menu_.layout(uiW, uiH, dpi, font);
    }
    lastW_ = uiW;
    lastH_ = uiH;
    lastDpi_ = dpi;
    layoutDirty_ = false;
}

bool DropdownOverlay::wantsClientHitTest(const IUiWindowHost&, const int cx, const int cy) const {
    if (!open_ || !menu_.isOpen()) return false;
    return menu_.hitTestAnyPanel(static_cast<float>(cx), static_cast<float>(cy));
}

bool DropdownOverlay::onKey(
        IUiWindowHost& host, const int key, const int, const int action, const int) {
    if (!open_) return false;
    if (action != ui_input::kPress && action != ui_input::kRepeat) return true;

    UiMenuKey mk = UiMenuKey::None;
    switch (key) {
        case ui_input::kKeyEscape: mk = UiMenuKey::Escape; break;
        case ui_input::kKeyUp:     mk = UiMenuKey::Up; break;
        case ui_input::kKeyDown:   mk = UiMenuKey::Down; break;
        case ui_input::kKeyLeft:   mk = UiMenuKey::Left; break;
        case ui_input::kKeyRight:  mk = UiMenuKey::Right; break;
        case ui_input::kKeyEnter:
        case ui_input::kKeyKpEnter: mk = UiMenuKey::Enter; break;
        default: break;
    }
    if (mk == UiMenuKey::None) return false;

    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    const float dpi = host.uiDpiScale();
    UiFontAtlas& font = host.uiFontAtlas();
    ensureMenuReady(uiW, uiH, dpi, font);

    const UiMenu::ClickResult res = menu_.onKey(mk, uiW, uiH, dpi, font);
    if (res.closed) {
        if (callbacks_.onDismiss) callbacks_.onDismiss();
        else close();
    }
    if (res.invokedCallback) {
        res.invokedCallback();
    } else if (res.invokedActionId != 0 && callbacks_.onInvokeItem) {
        callbacks_.onInvokeItem(res.invokedActionId);
    }
    host.markUiDirty();
    return true;
}

bool DropdownOverlay::onMouseButton(
        IUiWindowHost& host, const int button, const int action, const int,
        const double cx, const double cy) {
    if (!open_) return false;

    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    const float dpi = host.uiDpiScale();
    UiFontAtlas& font = host.uiFontAtlas();
    ensureMenuReady(uiW, uiH, dpi, font);

    const float px = static_cast<float>(cx - uiOffX);
    const float py = static_cast<float>(cy - uiOffY);

    if (button == ui_input::kMouseRight) {
        if (action == ui_input::kPress) {
            if (callbacks_.onDismiss) callbacks_.onDismiss();
            else close();
            host.markUiDirty();
        }
        return false;
    }

    if (button != ui_input::kMouseLeft) {
        if (action == ui_input::kPress) {
            if (callbacks_.onDismiss) callbacks_.onDismiss();
            else close();
            host.markUiDirty();
        }
        return true;
    }

    const bool inside = menu_.hitTestAnyPanel(px, py);
    if (!inside) {
        if (action == ui_input::kPress) {
            if (callbacks_.onPressOutside && callbacks_.onPressOutside(px, py)) {
                host.markUiDirty();
                return true;
            }
            if (callbacks_.onDismiss) callbacks_.onDismiss();
            else close();
            host.markUiDirty();
        }
        return true;
    }

    const bool isPress = (action == ui_input::kPress);
    const UiMenu::ClickResult res = menu_.onMouseButton(px, py, true, isPress, uiW, uiH, dpi, font);
    if (res.closed) {
        if (callbacks_.onDismiss) callbacks_.onDismiss();
        else close();
    }
    if (res.selectedColorSwatch >= 0 && callbacks_.onSelectColor) {
        callbacks_.onSelectColor(res.selectedColorSwatch);
    } else if (res.invokedCallback) {
        res.invokedCallback();
    } else if (res.invokedActionId != 0 && callbacks_.onInvokeItem) {
        callbacks_.onInvokeItem(res.invokedActionId);
    }
    host.markUiDirty();
    return true;
}

bool DropdownOverlay::onCursorPos(IUiWindowHost& host, const double cx, const double cy) {
    if (!open_) return false;

    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    const float dpi = host.uiDpiScale();
    UiFontAtlas& font = host.uiFontAtlas();
    ensureMenuReady(uiW, uiH, dpi, font);

    const float px = static_cast<float>(cx - uiOffX);
    const float py = static_cast<float>(cy - uiOffY);

    if (menu_.onMouseMove(px, py, uiW, uiH, dpi, font)) {
        host.markUiDirty();
    }
    if (menu_.hitTestAnyPanel(px, py)) {
        host.setUiCursorShape(menu_.hasInteractiveHover()
                ? platform::CursorShape::Hand
                : platform::CursorShape::Arrow);
        return true;
    }
    if (callbacks_.onHoverOutside && callbacks_.onHoverOutside(px, py)) {
        host.setUiCursorShape(platform::CursorShape::Hand);
        return true;
    }
    host.setUiCursorShape(platform::CursorShape::Arrow);
    return true;
}

bool DropdownOverlay::onScroll(IUiWindowHost& host, const double, const double) {
    if (!open_) return false;
    if (callbacks_.onDismiss) callbacks_.onDismiss();
    else close();
    host.markUiDirty();
    return true;
}

void DropdownOverlay::appendMesh(
        IUiWindowHost& host,
        const int, const int, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    if (!open_) return;
    ensureMenuReady(uiW, uiH, dpi, font);
    if (!menu_.isOpen()) return;
    UiMeshBuilder mb(uiW, uiH, vertices, indices);
    menu_.renderVulkan(mb, font, host.uiTheme(), uiW, uiH, dpi);
}
