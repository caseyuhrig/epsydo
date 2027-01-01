#include "ui/hud_overlay.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

bool HudOverlay::setContent(std::string text, const float opacity) {
    const float clamped = std::clamp(opacity, 0.0f, 1.0f);
    const bool newVis = !text.empty() && clamped > 0.005f;
    const bool oldVis = !text_.empty() && opacity_ > 0.005f;
    if (!newVis && !oldVis) {
        text_.clear();
        opacity_ = 0.0f;
        return false;
    }
    if (text == text_ && std::abs(clamped - opacity_) <= 0.005f) {
        return false;
    }
    text_ = std::move(text);
    opacity_ = clamped;
    return true;
}

void HudOverlay::appendMesh(
        IUiWindowHost&,
        const int, const int, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    if (text_.empty() || opacity_ <= 0.005f || uiW <= 0 || uiH <= 0) return;

    const float s = std::clamp(dpi, 1.0f, 3.0f);
    const float padX = dip(14.0f, s);
    const float pillH = dip(34.0f, s);
    const float radius = dip(10.0f, s);
    const float marginBottom = dip(16.0f, s);

    const float maxW = std::min(dip(760.0f, s), std::max(dip(80.0f, s), static_cast<float>(uiW) - dip(24.0f, s)));
    const float minW = std::min(dip(120.0f, s), maxW);
    const float maxTextW = std::max(dip(24.0f, s), maxW - padX * 2.0f);
    const std::string display = font.truncateToWidth(text_, UiFontSize::Regular, maxTextW);
    const float textW = font.measureText(display, UiFontSize::Regular).width;
    const float pillW = std::clamp(std::ceil(textW + padX * 2.0f), minW, maxW);

    const float x0 = std::round((static_cast<float>(uiW) - pillW) * 0.5f);
    const float x1 = x0 + pillW;
    const float y1 = std::round(static_cast<float>(uiH) - marginBottom);
    const float y0 = std::max(4.0f, y1 - pillH);

    const auto scaleAlpha = [&](const uint8_t a) -> uint8_t {
        return static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(static_cast<float>(a) * opacity_)), 0, 255));
    };

    UiMeshBuilder mb(uiW, uiH, vertices, indices);
    const UiRect pill{x0, y0, x1, y1};
    mb.rect(pill, ThemeColor{16, 18, 22, scaleAlpha(212)}, radius);
    mb.rect(pill, ThemeColor{86, 92, 104, scaleAlpha(235)}, radius, 1.0f);

    const float textX = x0 + std::max(padX, (pillW - textW) * 0.5f);
    mb.text(font, display, UiFontSize::Regular, textX, y0, pillH, /*centerY=*/true,
            ThemeColor{240, 244, 248, scaleAlpha(255)}, &pill);
}
