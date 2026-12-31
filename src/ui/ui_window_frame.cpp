#include "ui/ui_window_frame.hpp"

namespace {
constexpr float UI_RESIZE_EDGE_DIP = 8.0f;
}  // namespace

platform::ChromeHit hitTestUiWindowResizeBorder(
        const int fbWidth, const int fbHeight,
        const float dpiScale,
        const bool maximized,
        const float px, const float py) {
    if (maximized) return platform::ChromeHit::Client;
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
    return platform::ChromeHit::Client;
}

void drawUiWindowBorder(
        UiMeshBuilder& mb,
        const Theme& theme,
        const int fbWidth, const int fbHeight,
        const float dpiScale,
        const int borderPx,
        const bool focused) {
    if (borderPx <= 0 || fbWidth <= 0 || fbHeight <= 0) return;
    const ThemeColor borderCol = focused ? theme.borderActive : theme.borderInactive;
    const float cornerRad = dip(theme.cornerRadiusDip, dpiScale);
    mb.rect(0.0f, 0.0f, static_cast<float>(fbWidth), static_cast<float>(fbHeight),
            borderCol, cornerRad, static_cast<float>(borderPx));
}
