#pragma once

#include "ui_font.h"
#include "ui_primitives.h"

#include <cstdint>
#include <string>
#include <vector>

struct ToastNotification {
    ModalTone tone = ModalTone::Info;
    std::string title;
    std::string message;
    float opacity = 1.0f;
    float yOffsetPx = 0.0f;  // Positive shifts downward (used for rise-in / fade-down motion)
    bool closeHovered = false;
};

struct ToastLayout {
    UiRect card;
    UiRect closeBtn;
};

// Computes layout and appends a styled toast notification popup (left color bar, tone icon,
// dark gray/black card matching our modal dialogs, fuzzy drop shadow, and dismiss X) into the Vulkan UI mesh.
ToastLayout computeToastLayout(
        int fbWidth, int fbHeight, float dpiScale,
        float areaLeft, float areaRight, float bottomMarginPx,
        const ToastNotification& toast,
        UiFontAtlas& font);

bool hitTestToastClose(const ToastLayout& layout, float clientX, float clientY);

void appendToastNotificationMesh(
        int fbWidth, int fbHeight, float dpiScale,
        const ToastLayout& layout,
        const ToastNotification& toast,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices);
