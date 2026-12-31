#include "ui/ui_status_bar.hpp"

#include <algorithm>
#include <cmath>

UiStatusBarLayout computeUiStatusBarLayout(const UiRect& statusBar, const float dpiScale) {
    UiStatusBarLayout l;
    if (!statusBar.valid()) return l;
    const float sbBtnW = dip(22.0f, dpiScale);
    const float sbBtnH = dip(18.0f, dpiScale);
    const float sbCy = (statusBar.y0 + statusBar.y1) * 0.5f;
    l.plusBtn = {
        statusBar.x1 - dip(10.0f, dpiScale) - sbBtnW, sbCy - sbBtnH * 0.5f,
        statusBar.x1 - dip(10.0f, dpiScale), sbCy + sbBtnH * 0.5f
    };
    l.minusBtn = {
        l.plusBtn.x0 - dip(4.0f, dpiScale) - sbBtnW, sbCy - sbBtnH * 0.5f,
        l.plusBtn.x0 - dip(4.0f, dpiScale), sbCy + sbBtnH * 0.5f
    };
    return l;
}

void drawUiStatusBar(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiRect& statusBar,
        const UiStatusBarLayout& l,
        const std::string& leftText,
        const std::string& rightText,
        const bool minusHovered,
        const bool plusHovered) {
    if (!statusBar.valid()) return;
    const float s = dpiScale;
    const float stroke1 = std::max(1.0f, std::round(1.1f * s));
    const float statusTextTop = statusBar.y0;
    const float rw = rightText.empty()
            ? 0.0f
            : font.measureText(rightText, UiFontSize::Regular).width;
    const float statusLeftX = statusBar.x0 + dip(12.0f, s);
    const float rightAnchorX = l.minusBtn.valid()
            ? (l.minusBtn.x0 - dip(10.0f, s))
            : (statusBar.x1 - dip(12.0f, s));
    const float statusLeftRightLimit = rightAnchorX - dip(8.0f, s) - rw;
    const std::string leftStatus = font.truncateToWidth(
            leftText, UiFontSize::Regular, std::max(0.0f, statusLeftRightLimit - statusLeftX));
    mb.text(font, leftStatus, UiFontSize::Regular,
            statusLeftX, statusTextTop, statusBar.height(), true,
            theme.textPrimary, &statusBar);

    if (l.minusBtn.valid()) {
        if (minusHovered) {
            mb.rect(l.minusBtn, theme.itemHover, dip(3.0f, s));
        }
        mb.rect(l.minusBtn.x0 + dip(6.0f, s), (l.minusBtn.y0 + l.minusBtn.y1) * 0.5f,
                l.minusBtn.x1 - dip(6.0f, s), (l.minusBtn.y0 + l.minusBtn.y1) * 0.5f + stroke1,
                theme.iconDefault);
    }
    if (l.plusBtn.valid()) {
        if (plusHovered) {
            mb.rect(l.plusBtn, theme.itemHover, dip(3.0f, s));
        }
        mb.drawPlus((l.plusBtn.x0 + l.plusBtn.x1) * 0.5f,
                (l.plusBtn.y0 + l.plusBtn.y1) * 0.5f,
                dip(4.0f, s), stroke1, theme.iconDefault);
    }

    if (!rightText.empty()) {
        mb.text(font, rightText, UiFontSize::Regular,
                rightAnchorX - rw, statusTextTop, statusBar.height(),
                true, theme.textPrimary, &statusBar);
    }
}
