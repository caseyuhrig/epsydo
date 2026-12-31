#include "ui/dropdown_overlay.hpp"

#include <GLFW/glfw3.h>

#include <utility>

void DropdownOverlay::open(Callbacks callbacks) {
    callbacks_ = std::move(callbacks);
    open_ = true;
    layoutDirty_ = true;
    hovered_ = {};
    pressed_ = {};
}

bool DropdownOverlay::close() {
    if (!open_) return false;
    open_ = false;
    layoutDirty_ = true;
    layout_ = {};
    hovered_ = {};
    pressed_ = {};
    return true;
}

void DropdownOverlay::clearLayout() {
    layout_ = {};
    layoutDirty_ = true;
}

void DropdownOverlay::ensureLayout(
        IUiWindowHost&, const int uiW, const int uiH, const float dpi, UiFontAtlas& font) {
    if (!open_ || !callbacks_.buildLayout) return;
    if (!layoutDirty_ && layout_.rect.valid() && uiW == lastW_ && uiH == lastH_ && dpi == lastDpi_) {
        return;
    }
    layout_ = callbacks_.buildLayout(uiW, uiH, dpi, font);
    lastW_ = uiW;
    lastH_ = uiH;
    lastDpi_ = dpi;
    layoutDirty_ = false;
}

bool DropdownOverlay::wantsClientHitTest(const IUiWindowHost&, const int cx, const int cy) const {
    if (!open_) return false;
    return layout_.rect.valid() && layout_.rect.contains(static_cast<float>(cx), static_cast<float>(cy));
}

bool DropdownOverlay::onKey(
        IUiWindowHost& host, const int key, const int, const int action, const int) {
    if (!open_) return false;
    if (key == GLFW_KEY_ESCAPE && action == GLFW_PRESS) {
        if (callbacks_.onDismiss) callbacks_.onDismiss();
        else close();
        host.markUiDirty();
        return true;
    }
    return false;
}

bool DropdownOverlay::onMouseButton(
        IUiWindowHost& host, const int button, const int action, const int,
        const double cx, const double cy) {
    if (!open_) return false;

    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    ensureLayout(host, uiW, uiH, host.uiDpiScale(), host.uiFontAtlas());

    const float px = static_cast<float>(cx - uiOffX);
    const float py = static_cast<float>(cy - uiOffY);

    if (button == GLFW_MOUSE_BUTTON_RIGHT) {
        if (action == GLFW_PRESS) {
            if (callbacks_.onDismiss) callbacks_.onDismiss();
            else close();
            host.markUiDirty();
        }
        return false;
    }

    if (button != GLFW_MOUSE_BUTTON_LEFT) {
        if (action == GLFW_PRESS) {
            if (callbacks_.onDismiss) callbacks_.onDismiss();
            else close();
            host.markUiDirty();
        }
        return true;
    }

    const UiDropdownHit hit = hitTestUiDropdown(layout_, px, py);
    if (action == GLFW_PRESS) {
        if (hit.kind == UiDropdownHit::Kind::Item || hit.kind == UiDropdownHit::Kind::ColorSwatch) {
            pressed_ = hit;
            return true;
        }
        if (hit.kind == UiDropdownHit::Kind::Backdrop) {
            pressed_ = {};
            return true;
        }
        // Clicked outside the popup rect: let toolbar triggers switch/toggle or dismiss cleanly.
        pressed_ = {};
        if (callbacks_.onPressOutside && callbacks_.onPressOutside(px, py)) {
            host.markUiDirty();
            return true;
        }
        if (callbacks_.onDismiss) callbacks_.onDismiss();
        else close();
        host.markUiDirty();
        return true;
    }

    if (action == GLFW_RELEASE) {
        const UiDropdownHit armed = std::exchange(pressed_, {});
        if (armed.kind != UiDropdownHit::Kind::None && armed.kind == hit.kind && armed.index == hit.index) {
            if (armed.kind == UiDropdownHit::Kind::ColorSwatch) {
                if (callbacks_.onSelectColor) callbacks_.onSelectColor(armed.index);
            } else if (armed.kind == UiDropdownHit::Kind::Item &&
                       armed.index >= 0 &&
                       static_cast<size_t>(armed.index) < layout_.items.size()) {
                const auto& item = layout_.items[static_cast<size_t>(armed.index)];
                if (!item.isSeparator && item.enabled && callbacks_.onInvokeItem) {
                    callbacks_.onInvokeItem(item.actionId);
                }
            }
            host.markUiDirty();
        }
        return true;
    }

    return true;
}

bool DropdownOverlay::onCursorPos(IUiWindowHost& host, const double cx, const double cy) {
    if (!open_) return false;

    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    host.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    ensureLayout(host, uiW, uiH, host.uiDpiScale(), host.uiFontAtlas());

    const float px = static_cast<float>(cx - uiOffX);
    const float py = static_cast<float>(cy - uiOffY);
    const UiDropdownHit hit = hitTestUiDropdown(layout_, px, py);

    if (hit.kind != hovered_.kind || hit.index != hovered_.index) {
        hovered_ = hit;
        host.markUiDirty();
    }

    if (hit.kind == UiDropdownHit::Kind::Item || hit.kind == UiDropdownHit::Kind::ColorSwatch) {
        host.setUiCursorShape(platform::CursorShape::Hand);
        return true;
    }
    if (hit.kind == UiDropdownHit::Kind::Backdrop) {
        host.setUiCursorShape(platform::CursorShape::Arrow);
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
    if (!open_ || host.isModalActive()) return;
    ensureLayout(host, uiW, uiH, dpi, font);
    if (!layout_.rect.valid()) return;

    const int selectedColor = callbacks_.selectedColorIndex ? callbacks_.selectedColorIndex() : 0;
    UiMeshBuilder mb(uiW, uiH, vertices, indices);
    drawUiDropdownMenu(mb, font, host.uiTheme(), dpi, layout_, selectedColor, hovered_);
}
