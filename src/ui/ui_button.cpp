#include "ui/ui_button.hpp"

#include <algorithm>
#include <cmath>

void drawUiButton(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiRect& rect,
        const UiButtonVisual& vis) {
    if (!rect.valid()) return;
    const float s = dpiScale;
    const float rad = dip(vis.cornerRadiusDip, s);
    const bool dark = theme.darkMode;
    const bool disabled = !vis.enabled;
    const bool hov = !disabled && vis.hovered;
    const bool prs = !disabled && vis.pressed && hov;
    const bool activeFocus = !disabled && (vis.focused || vis.selected);

    // Every button across the system uses the exact same focus/selected border treatment;
    // only the underlying fill & label color vary between Neutral and Tone buttons.
    const ThemeColor focusBorder = dark ? ThemeColor{214, 218, 228, 255} : ThemeColor{42, 46, 56, 255};
    const float bdStroke = activeFocus ? std::max(1.5f, dip(1.8f, s)) : 1.0f;

    ThemeColor bg{};
    ThemeColor bd{};
    ThemeColor fg{};

    if (vis.style == UiButtonStyle::Neutral) {
        bg = dark
                ? (prs ? ThemeColor{26, 26, 29, 255}
                       : (hov ? ThemeColor{52, 52, 58, 255}
                              : (activeFocus ? ThemeColor{42, 42, 48, 255} : ThemeColor{31, 31, 34, 255})))
                : (prs ? ThemeColor{228, 230, 236, 255}
                       : (hov ? ThemeColor{242, 244, 248, 255}
                              : (activeFocus ? ThemeColor{240, 242, 248, 255} : ThemeColor{255, 255, 255, 255})));
        bd = activeFocus
                ? focusBorder
                : (dark ? ThemeColor{56, 56, 62, 255} : ThemeColor{208, 210, 216, 255});
        fg = disabled
                ? (dark ? ThemeColor{140, 142, 148, 255} : ThemeColor{132, 134, 140, 255})
                : (dark ? ThemeColor{244, 244, 247, 255} : ThemeColor{24, 24, 28, 255});
    } else {
        const ModalTonePalette pal = modalTonePalette(vis.tone);
        const bool lightDanger = (!dark && vis.tone == ModalTone::Danger);
        if (lightDanger) {
            bg = prs ? ThemeColor{152, 28, 18, 255}
                     : (hov ? ThemeColor{178, 36, 22, 255}
                            : (activeFocus ? ThemeColor{184, 38, 24, 255} : ThemeColor{196, 43, 28, 255}));
            bd = activeFocus ? focusBorder : ThemeColor{172, 34, 22, 255};
            fg = ThemeColor{255, 255, 255, 255};
        } else {
            bg = prs ? pal.btnPressed : (hov ? pal.btnHover : (activeFocus ? pal.btnHover : pal.btnBg));
            bd = activeFocus ? focusBorder : pal.btnBorder;
            fg = disabled
                    ? (dark ? ThemeColor{140, 142, 148, 255} : ThemeColor{132, 134, 140, 255})
                    : pal.btnText;
        }
    }

    mb.rect(rect, bg, rad);
    mb.rect(rect, bd, rad, bdStroke);
    if (!vis.label.empty()) {
        const float tw = font.measureText(vis.label, vis.fontSize).width;
        mb.text(font, vis.label, vis.fontSize,
                std::round(rect.x0 + (rect.width() - tw) * 0.5f),
                rect.y0, rect.height(), /*vCenter=*/true, fg, &rect);
    }
}

platform::CursorShape UiButton::cursorShape() const {
    return enabled() ? platform::CursorShape::Hand : platform::CursorShape::Arrow;
}

bool UiButton::onMouseDown(const float, const float, const int button, const int) {
    if (!enabled() || button != ui_input::kMouseLeft) return false;
    armed_ = true;
    markDirty();
    return true;
}

bool UiButton::onMouseUp(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft || !armed_) return false;
    armed_ = false;
    markDirty();
    if (enabled() && bounds().contains(x, y) && onClick) {
        onClick();
    }
    return true;
}

bool UiButton::onKey(const int key, const int, const int action, const int) {
    if (!enabled() || action != ui_input::kPress) return false;
    if (key == ui_input::kKeyEnter || key == ui_input::kKeyKpEnter || key == ui_input::kKeySpace) {
        if (onClick) onClick();
        return true;
    }
    return false;
}

void UiButton::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    UiButtonVisual vis;
    vis.label = label;
    vis.style = style;
    vis.tone = tone;
    vis.fontSize = fontSize;
    vis.cornerRadiusDip = cornerRadiusDip;
    vis.enabled = enabled();
    vis.hovered = hovered();
    vis.pressed = pressed() && armed_;
    vis.focused = focused();
    vis.selected = selected();
    drawUiButton(mb, ctx.font, ctx.theme, ctx.dpiScale, bounds(), vis);
}
