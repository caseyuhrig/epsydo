#pragma once

#include <cstdint>

struct ThemeColor {
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 255;

    float rf() const { return static_cast<float>(r) / 255.0f; }
    float gf() const { return static_cast<float>(g) / 255.0f; }
    float bf() const { return static_cast<float>(b) / 255.0f; }
    float af() const { return static_cast<float>(a) / 255.0f; }
};

// Complete color & geometry palette for the Explorer / Thumbnail window.
// Defaults to introspecting the live Windows 11 system theme & accent colors;
// future custom themes can populate this struct directly.
struct ExplorerTheme {
    bool darkMode = true;
    bool accentOnBorder = false;

    // Outer 1px custom window border (mimics Windows 11 DWM hairline border).
    ThemeColor borderActive{72, 72, 72, 255};
    ThemeColor borderInactive{52, 52, 52, 255};

    // System accent color (and lightened/darkened variant for text/selection accents).
    ThemeColor accent{96, 205, 255, 255};
    ThemeColor accentSolid{0, 120, 212, 255};

    // Layered Win11 Explorer surfaces (measured from Windows 11 File Explorer).
    ThemeColor titleBarBg{12, 18, 24, 255};        // Mica-Alt-style darkest top strip
    ThemeColor activeTabBg{26, 33, 38, 255};       // Active tab + address bar band
    ThemeColor tabHoverBg{36, 44, 50, 255};        // Hovered inactive tab
    ThemeColor addressPillBg{39, 46, 50, 255};     // Address bar & search pill fill
    ThemeColor addressPillBorder{58, 66, 72, 255}; // Subtle pill outline
    ThemeColor commandBarBg{25, 25, 25, 255};      // Command toolbar band
    ThemeColor navPaneBg{25, 25, 25, 255};         // Left Shell Namespace pane
    ThemeColor contentBg{23, 23, 23, 255};         // Main GPU thumbnail grid backdrop
    ThemeColor detailsPaneBg{25, 25, 25, 255};     // Right Details panel
    ThemeColor statusBarBg{28, 28, 28, 255};       // Bottom status bar

    // Hairline dividers & scrollbars.
    ThemeColor separator{54, 54, 54, 255};
    ThemeColor subtleDivider{42, 42, 42, 255};
    ThemeColor scrollbarTrack{34, 34, 36, 255};
    ThemeColor scrollbarThumb{106, 114, 126, 255};
    ThemeColor scrollbarThumbHover{138, 146, 160, 255};

    // Interactive item states.
    ThemeColor itemHover{255, 255, 255, 16};
    ThemeColor itemSelected{255, 255, 255, 28};
    ThemeColor itemPressed{255, 255, 255, 10};
    ThemeColor closeHoverBg{196, 43, 28, 255};
    ThemeColor closePressedBg{176, 35, 22, 255};

    // Typography & icons.
    ThemeColor textPrimary{243, 243, 243, 255};
    ThemeColor textSecondary{186, 190, 196, 255};
    ThemeColor textDisabled{110, 114, 120, 255};
    ThemeColor iconDefault{228, 232, 236, 255};
    ThemeColor iconMuted{148, 154, 162, 255};

    // Window corner radius (in DIPs, 8 matches Windows 11).
    float cornerRadiusDip = 8.0f;
    float borderThicknessDip = 1.0f;

    // Introspects live Windows 11 theme, accent, and border colors from Registry / DWM.
    static ExplorerTheme fromWindowsSystem();
};
