#include "ui/ui_icons.hpp"

#include <algorithm>
#include <cmath>

void drawUiIcon(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const UiIcon icon,
        const float pxSize,
        const float cx, const float cy,
        const ThemeColor color,
        const float dpiScale,
        const UiRect* clip,
        const ThemeColor restoreBackdrop) {
    if (icon == UiIcon::None || color.a == 0) return;

    const uint32_t glyph = uiIconFluentGlyph(icon);
    if (glyph != 0 && font.hasIconFont()) {
        mb.iconGlyph(font, glyph, pxSize, cx, cy, color, clip);
        return;
    }

    const float s = dpiScale;
    const float stroke1 = std::max(1.0f, std::round(1.1f * s));
    const float stroke12 = std::max(1.2f, 1.35f * s);
    const float r = std::max(2.0f, pxSize * 0.44f);
    if (clip != nullptr && (cx + r < clip->x0 || cx - r > clip->x1 || cy + r < clip->y0 || cy - r > clip->y1)) {
        return;
    }

    switch (icon) {
        case UiIcon::Close:
            mb.drawCloseX(cx, cy, r, stroke1, color);
            break;
        case UiIcon::Add:
            mb.drawPlus(cx, cy, r, stroke1, color);
            break;
        case UiIcon::Minimize:
            mb.rect(cx - r, cy, cx + r, cy + stroke1, color);
            break;
        case UiIcon::Maximize:
            mb.rect(cx - r, cy - r, cx + r, cy + r, color, 0.0f, stroke1);
            break;
        case UiIcon::Restore:
            mb.rect(cx - r + dip(1.5f, s), cy - r - dip(1.5f, s),
                    cx + r + dip(1.5f, s), cy + r - dip(1.5f, s), color, 0.0f, stroke1);
            if (restoreBackdrop.a > 0) {
                mb.rect(cx - r - dip(1.0f, s), cy - r + dip(1.0f, s),
                        cx + r - dip(1.0f, s), cy + r + dip(1.0f, s), restoreBackdrop);
            }
            mb.rect(cx - r - dip(1.0f, s), cy - r + dip(1.0f, s),
                    cx + r - dip(1.0f, s), cy + r + dip(1.0f, s), color, 0.0f, stroke1);
            break;
        case UiIcon::ArrowLeft:
            mb.drawArrowLeft(cx, cy, r, stroke12, color);
            break;
        case UiIcon::ArrowRight:
            mb.drawArrowRight(cx, cy, r, stroke12, color);
            break;
        case UiIcon::ArrowUp:
            mb.drawArrowUp(cx, cy, r, stroke12, color);
            break;
        case UiIcon::Refresh:
            mb.drawRefresh(cx, cy, r, stroke12, color);
            break;
        case UiIcon::ChevronRight:
            mb.drawChevronRight(cx, cy, r * 0.8f, stroke1, color);
            break;
        case UiIcon::ChevronDown:
        case UiIcon::ScrollDown:
            mb.drawChevronDown(cx, cy, r * 0.8f, stroke1, color);
            break;
        case UiIcon::ChevronUp:
        case UiIcon::ScrollUp:
            mb.drawChevronUp(cx, cy, r * 0.8f, stroke1, color);
            break;
        case UiIcon::Search:
            mb.drawMagnifier(cx, cy, r, stroke12, color);
            break;
        case UiIcon::Pin:
            mb.drawPin(cx, cy, r * 0.9f, stroke1, color);
            break;
        case UiIcon::Check: {
            const float st = std::max(1.3f, dip(1.5f, s));
            mb.line(cx - r * 0.82f, cy, cx - r * 0.20f, cy + r * 0.62f, st, color);
            mb.line(cx - r * 0.24f, cy + r * 0.62f, cx + r * 0.85f, cy - r * 0.65f, st, color);
            break;
        }
        default:
            break;
    }
}
