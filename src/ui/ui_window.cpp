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
    const platform::ChromeHit edgeHit = hitTestUiWindowResizeBorder(
            fbWidth, fbHeight, dpiScale, maximized, px, py);
    if (edgeHit != platform::ChromeHit::Client) {
        return edgeHit;
    }
    return isCaptionDrag ? platform::ChromeHit::Caption : platform::ChromeHit::Client;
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
