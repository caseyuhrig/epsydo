#include "ui/ui_window.hpp"
#include "ui/modal_dialog.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

UiWindow::UiWindow() {
    inputRouter.setRoot(&rootControl);
    inputRouter.setOverlays(&overlays);
    rootControl.bindEventContext(&inputRouter, this);
}

void UiWindow::setLayoutManager(std::unique_ptr<LayoutManager> lm) {
    rootControl.setLayoutManager(std::move(lm));
}

LayoutManager* UiWindow::getLayoutManager() const {
    return rootControl.getLayoutManager();
}

void UiWindow::performLayout(const int fbWidth, const int fbHeight, const bool maximized) {
    const float dpi = std::clamp(uiDpiScale(), 1.0f, 3.0f);
    const float b = static_cast<float>(computeBorderPx(dpi, maximized));
    LayoutContext ctx;
    ctx.bounds = {b, b, std::max(b, static_cast<float>(fbWidth) - b), std::max(b, static_cast<float>(fbHeight) - b)};
    ctx.dpiScale = dpi;
    ctx.theme = &theme;
    ctx.font = &uiFontAtlas();
    rootControl.layout(ctx);
}

int UiWindow::computeBorderPx(const float dpiScale, const bool maximized) const {
    if (maximized) return 0;
    return std::max(1, static_cast<int>(std::lround(theme.borderThicknessDip * dpiScale)));
}

platform::ChromeHit UiWindow::hitTestWindowChrome(
        const int fbWidth, const int fbHeight, const float dpiScale, const bool maximized,
        const float px, const float py, const bool isCaptionDrag) const {
    if (!maximized) {
        constexpr float UI_RESIZE_EDGE_DIP = 8.0f;
        const float edge = dip(UI_RESIZE_EDGE_DIP, dpiScale);
        const bool onLeft = px < edge;
        const bool onRight = px >= static_cast<float>(fbWidth) - edge;
        const bool onTop = py < edge;
        const bool onBottom = py >= static_cast<float>(fbHeight) - edge;
        if (onTop && onLeft) return platform::ChromeHit::ResizeTopLeft;
        if (onTop && onRight) return platform::ChromeHit::ResizeTopRight;
        if (onBottom && onLeft) return platform::ChromeHit::ResizeBottomLeft;
        if (onBottom && onRight) return platform::ChromeHit::ResizeBottomRight;
        if (onLeft) return platform::ChromeHit::ResizeLeft;
        if (onRight) return platform::ChromeHit::ResizeRight;
        if (onTop) return platform::ChromeHit::ResizeTop;
        if (onBottom) return platform::ChromeHit::ResizeBottom;
    }
    return isCaptionDrag ? platform::ChromeHit::Caption : platform::ChromeHit::Client;
}

void UiWindow::drawWindowBorder(
        UiMeshBuilder& mb,
        const int fbWidth, const int fbHeight, const float dpiScale,
        const int borderPx, const bool focused) const {
    if (borderPx <= 0 || fbWidth <= 0 || fbHeight <= 0) return;
    const ThemeColor borderCol = focused ? theme.borderActive : theme.borderInactive;
    const float cornerRad = dip(theme.cornerRadiusDip, dpiScale);
    mb.rect(0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight),
            borderCol, cornerRad, static_cast<float>(borderPx));
}

ModalDialogState& UiWindow::modalState() {
    static ModalDialogState sEmpty;
    return sEmpty;
}

const ModalDialogState& UiWindow::modalState() const {
    static const ModalDialogState sEmpty;
    return sEmpty;
}

ModalDialogLayout& UiWindow::modalLayout() {
    static ModalDialogLayout sEmpty;
    return sEmpty;
}
