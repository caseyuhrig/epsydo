#include "explorer_theme.h"

#include "platform.h"

#include <algorithm>
#include <cmath>

namespace {

uint8_t clampByte(const int v) {
    return static_cast<uint8_t>(std::clamp(v, 0, 255));
}

ThemeColor blendColor(const ThemeColor base, const ThemeColor tint, const float alpha) {
    const float a = std::clamp(alpha, 0.0f, 1.0f);
    return {
        clampByte(static_cast<int>(std::lround(base.r * (1.0f - a) + tint.r * a))),
        clampByte(static_cast<int>(std::lround(base.g * (1.0f - a) + tint.g * a))),
        clampByte(static_cast<int>(std::lround(base.b * (1.0f - a) + tint.b * a))),
        255
    };
}

ThemeColor lightenColor(const ThemeColor c, const float amount) {
    return blendColor(c, {255, 255, 255, 255}, amount);
}

}  // namespace

ExplorerTheme ExplorerTheme::fromWindowsSystem() {
    ExplorerTheme t;
    const platform::SystemThemeInfo sys = platform::querySystemThemeInfo();
    t.darkMode = sys.darkMode;
    t.accentOnBorder = sys.accentOnBorder;

    const ThemeColor sysAccent{sys.accentR, sys.accentG, sys.accentB, 255};
    t.accentSolid = sysAccent;
    t.accent = t.darkMode ? lightenColor(sysAccent, 0.35f) : sysAccent;

    if (t.darkMode) {
        // Calibrated directly to Windows 11 File Explorer dark surfaces (with subtle accent tint).
        t.titleBarBg = blendColor({16, 16, 18, 255}, sysAccent, 0.06f);
        t.activeTabBg = blendColor({32, 32, 34, 255}, sysAccent, 0.06f);
        t.tabHoverBg = blendColor({42, 42, 46, 255}, sysAccent, 0.06f);
        t.addressPillBg = blendColor({44, 44, 48, 255}, sysAccent, 0.05f);
        t.addressPillBorder = {64, 66, 70, 255};
        t.commandBarBg = {25, 25, 25, 255};
        t.navPaneBg = {25, 25, 25, 255};
        t.contentBg = {23, 23, 23, 255};
        t.detailsPaneBg = {25, 25, 25, 255};
        t.statusBarBg = {28, 28, 28, 255};

        t.borderActive = t.accentOnBorder ? sysAccent : ThemeColor{72, 72, 72, 255};
        t.borderInactive = {52, 52, 52, 255};

        t.separator = {56, 56, 56, 255};
        t.subtleDivider = {44, 44, 44, 255};
        t.scrollbarTrack = {0, 0, 0, 0};
        t.scrollbarThumb = {68, 72, 78, 255};
        t.scrollbarThumbHover = {144, 150, 162, 255};

        t.itemHover = {255, 255, 255, 16};
        t.itemSelected = {255, 255, 255, 28};
        t.itemPressed = {255, 255, 255, 10};

        t.textPrimary = {243, 243, 243, 255};
        t.textSecondary = {184, 188, 194, 255};
        t.textDisabled = {108, 112, 118, 255};
        t.iconDefault = {230, 234, 238, 255};
        t.iconMuted = {152, 158, 166, 255};
    } else {
        t.titleBarBg = blendColor({232, 234, 238, 255}, sysAccent, 0.05f);
        t.activeTabBg = {249, 249, 249, 255};
        t.tabHoverBg = {240, 242, 246, 255};
        t.addressPillBg = {255, 255, 255, 255};
        t.addressPillBorder = {218, 220, 224, 255};
        t.commandBarBg = {247, 247, 247, 255};
        t.navPaneBg = {243, 243, 243, 255};
        t.contentBg = {255, 255, 255, 255};
        t.detailsPaneBg = {247, 247, 247, 255};
        t.statusBarBg = {243, 243, 243, 255};

        t.borderActive = t.accentOnBorder ? sysAccent : ThemeColor{198, 198, 198, 255};
        t.borderInactive = {216, 216, 216, 255};

        t.separator = {224, 224, 224, 255};
        t.subtleDivider = {232, 232, 232, 255};
        t.scrollbarTrack = {0, 0, 0, 0};
        t.scrollbarThumb = {192, 196, 202, 255};
        t.scrollbarThumbHover = {122, 126, 136, 255};

        t.itemHover = {0, 0, 0, 12};
        t.itemSelected = {0, 0, 0, 22};
        t.itemPressed = {0, 0, 0, 8};

        t.textPrimary = {24, 24, 24, 255};
        t.textSecondary = {92, 96, 102, 255};
        t.textDisabled = {162, 166, 172, 255};
        t.iconDefault = {38, 42, 48, 255};
        t.iconMuted = {112, 118, 126, 255};
    }
    return t;
}
