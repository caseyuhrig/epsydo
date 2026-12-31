#pragma once

#include "platform/platform.hpp"
#include "ui/theme.hpp"
#include "ui/ui_primitives.hpp"

// Generic frameless window chrome helpers (resize-edge hit-testing and 1px rounded outer border)
// reusable by any borderless Vulkan window.
platform::ChromeHit hitTestUiWindowResizeBorder(
        int fbWidth, int fbHeight,
        float dpiScale,
        bool maximized,
        float px, float py);

void drawUiWindowBorder(
        UiMeshBuilder& mb,
        const Theme& theme,
        int fbWidth, int fbHeight,
        float dpiScale,
        int borderPx,
        bool focused);
