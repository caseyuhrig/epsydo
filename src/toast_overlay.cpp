#include "toast_overlay.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float TOAST_LEFT_COL_DIP = 52.0f;
constexpr float TOAST_CLOSE_MARGIN_DIP = 8.0f;
constexpr float TOAST_CLOSE_SIZE_DIP = 22.0f;
constexpr float TOAST_TEXT_CLOSE_GAP_DIP = 6.0f;
constexpr float TOAST_PAD_Y_DIP = 13.0f;
constexpr float TOAST_GAP_Y_DIP = 3.0f;
constexpr float TOAST_MIN_TEXT_W_DIP = 60.0f;

void drawToastToneIcon(UiMeshBuilder& mb, const ModalTone tone, const float cx, const float cy,
                       const float r, const ThemeColor c, const float s) {
    const float st = std::max(1.5f, dip(1.85f, s));
    switch (tone) {
        case ModalTone::Danger: {
            // Circle outline + crisp X
            mb.rect(cx - r, cy - r, cx + r, cy + r, c, r, st);
            mb.drawCloseX(cx, cy, r * 0.42f, st, c);
            break;
        }
        case ModalTone::Positive: {
            // Circle outline + crisp checkmark
            mb.rect(cx - r, cy - r, cx + r, cy + r, c, r, st);
            mb.line(cx - r * 0.42f, cy + r * 0.02f, cx - r * 0.10f, cy + r * 0.34f, st, c);
            mb.line(cx - r * 0.14f, cy + r * 0.34f, cx + r * 0.44f, cy - r * 0.30f, st, c);
            break;
        }
        case ModalTone::Warning: {
            // Crisp equilateral warning triangle + "!"
            const float topY = cy - r * 0.92f;
            const float botY = cy + r * 0.82f;
            const float halfW = r * 1.02f;
            mb.line(cx, topY, cx + halfW, botY, st, c);
            mb.line(cx + halfW, botY, cx - halfW, botY, st, c);
            mb.line(cx - halfW, botY, cx, topY, st, c);
            mb.line(cx, cy - r * 0.32f, cx, cy + r * 0.24f, st, c);
            const float dotR = std::max(1.1f, r * 0.115f);
            mb.rect(cx - dotR, cy + r * 0.48f - dotR, cx + dotR, cy + r * 0.48f + dotR, c, dotR);
            break;
        }
        case ModalTone::Info: {
            // Circle outline + crisp "i"
            mb.rect(cx - r, cy - r, cx + r, cy + r, c, r, st);
            const float dotR = std::max(1.1f, r * 0.125f);
            mb.rect(cx - dotR, cy - r * 0.42f - dotR, cx + dotR, cy - r * 0.42f + dotR, c, dotR);
            mb.line(cx, cy - r * 0.10f, cx, cy + r * 0.46f, st, c);
            break;
        }
        case ModalTone::Custom: {
            // 4-point sparkle outline + tiny secondary sparkle
            auto drawSparkle = [&](const float sx, const float sy, const float sr, const float sw) {
                const float mid = sr * 0.28f;
                mb.line(sx, sy - sr, sx + mid, sy - mid, sw, c);
                mb.line(sx + mid, sy - mid, sx + sr, sy, sw, c);
                mb.line(sx + sr, sy, sx + mid, sy + mid, sw, c);
                mb.line(sx + mid, sy + mid, sx, sy + sr, sw, c);
                mb.line(sx, sy + sr, sx - mid, sy + mid, sw, c);
                mb.line(sx - mid, sy + mid, sx - sr, sy, sw, c);
                mb.line(sx - sr, sy, sx - mid, sy - mid, sw, c);
                mb.line(sx - mid, sy - mid, sx, sy - sr, sw, c);
            };
            drawSparkle(cx - r * 0.08f, cy + r * 0.05f, r * 0.92f, st * 0.88f);
            const float subR = r * 0.30f;
            const float subCx = cx + r * 0.72f;
            const float subCy = cy - r * 0.62f;
            mb.line(subCx - subR, subCy, subCx + subR, subCy, st * 0.75f, c);
            mb.line(subCx, subCy - subR, subCx, subCy + subR, st * 0.75f, c);
            break;
        }
    }
}

}  // namespace

ToastLayout computeToastLayout(
        const int fbWidth, const int fbHeight, const float dpiScale,
        const float areaLeft, const float areaRight, const float bottomMarginPx,
        const ToastNotification& toast,
        UiFontAtlas& font) {
    ToastLayout l;
    if (fbWidth <= 0 || fbHeight <= 0 || (toast.title.empty() && toast.message.empty())) return l;
    const float s = std::clamp(dpiScale, 1.0f, 3.0f);

    const float effLeft = std::clamp(areaLeft, 0.0f, static_cast<float>(fbWidth));
    const float effRight = std::clamp(areaRight, effLeft, static_cast<float>(fbWidth));
    const float areaW = std::max(dip(200.0f, s), effRight - effLeft);

    const float maxW = std::max(dip(200.0f, s), std::min(dip(380.0f, s), areaW - dip(32.0f, s)));
    const float minW = std::min(dip(250.0f, s), maxW);
    const float leftColW = dip(TOAST_LEFT_COL_DIP, s);
    const float closeMargin = dip(TOAST_CLOSE_MARGIN_DIP, s);
    const float closeSz = dip(TOAST_CLOSE_SIZE_DIP, s);
    const float textCloseGap = dip(TOAST_TEXT_CLOSE_GAP_DIP, s);
    const float rightColW = closeMargin + closeSz + textCloseGap;

    const bool hasSub = !toast.message.empty();
    const float titleW = toast.title.empty() ? 0.0f
            : font.measureWidth(toast.title, hasSub ? UiFontSize::Medium : UiFontSize::Regular);
    const float msgW = hasSub ? font.measureWidth(toast.message, UiFontSize::Regular) : 0.0f;
    const float desiredW = leftColW + std::max(titleW, msgW) + rightColW + dip(8.0f, s);
    const float cardW = std::round(std::clamp(desiredW, minW, maxW));
    const float textMaxW = std::max(dip(TOAST_MIN_TEXT_W_DIP, s), cardW - leftColW - rightColW);

    const float titleH = toast.title.empty() ? 0.0f
            : font.lineHeight(hasSub ? UiFontSize::Medium : UiFontSize::Regular);
    float msgH = 0.0f;
    if (hasSub) {
        std::vector<UiGlyphQuad> dummy;
        msgH = font.layoutParagraph(toast.message, UiFontSize::Regular, 0.0f, 0.0f, textMaxW, dummy);
    }

    const float padY = dip(TOAST_PAD_Y_DIP, s);
    const float gapY = (titleH > 0.0f && msgH > 0.0f) ? dip(TOAST_GAP_Y_DIP, s) : 0.0f;
    const float cardH = std::round(std::max(dip(hasSub ? 64.0f : 48.0f, s), padY * 2.0f + titleH + gapY + msgH));

    const float centerX = (effLeft + effRight) * 0.5f;
    const float minX0 = dip(12.0f, s);
    const float maxX0 = std::max(minX0, static_cast<float>(fbWidth) - dip(12.0f, s) - cardW);
    const float x0 = std::round(std::clamp(centerX - cardW * 0.5f, minX0, maxX0));
    const float x1 = x0 + cardW;
    const float baseY1 = std::max(dip(12.0f, s) + cardH, static_cast<float>(fbHeight) - bottomMarginPx);
    const float baseY0 = std::max(dip(12.0f, s), baseY1 - cardH);
    const float y0 = std::round(baseY0 + toast.yOffsetPx);
    const float y1 = y0 + cardH;

    l.card = {x0, y0, x1, y1};
    l.closeBtn = {
        l.card.x1 - closeMargin - closeSz,
        l.card.y0 + closeMargin,
        l.card.x1 - closeMargin,
        l.card.y0 + closeMargin + closeSz
    };
    return l;
}

bool hitTestToastClose(const ToastLayout& layout, const float clientX, const float clientY) {
    return layout.closeBtn.valid() && layout.closeBtn.contains(clientX, clientY);
}

void appendToastNotificationMesh(
        const int fbWidth, const int fbHeight, const float dpiScale,
        const ToastLayout& l,
        const ToastNotification& toast,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices) {
    if (fbWidth <= 0 || fbHeight <= 0 || !l.card.valid() || toast.opacity <= 0.01f) return;
    UiMeshBuilder mb(fbWidth, fbHeight, outVertices, outIndices);
    const float s = std::clamp(dpiScale, 1.0f, 3.0f);
    const float op = std::clamp(toast.opacity, 0.0f, 1.0f);
    const float rad = dip(9.0f, s);
    const ModalTonePalette pal = modalTonePalette(toast.tone);

    // Use our exact modal dialog dark gray/black palette.
    const ThemeColor cardBg = withAlphaScale({22, 22, 24, 250}, op);
    const ThemeColor cardBorder = withAlphaScale({54, 54, 58, 255}, op);
    const ThemeColor accentCol = withAlphaScale(pal.accent, op);

    // 1. Two-layer fuzzy SDF drop shadow (same top-left lighting as dialogs).
    mb.softShadow(l.card, dip(2.5f, s), dip(5.0f, s), rad, dip(24.0f, s), withAlphaScale({0, 0, 0, 130}, op));
    mb.softShadow(l.card, dip(1.0f, s), dip(2.0f, s), rad, dip(8.0f, s), withAlphaScale({0, 0, 0, 100}, op));

    // 2. Single-pass rounded card background + inset rounded left accent pill (avoids fade double-blending).
    mb.rect(l.card, cardBg, rad);
    const float stripeW = dip(4.0f, s);
    const float stripeInsetX = dip(5.0f, s);
    const float stripeInsetY = dip(8.0f, s);
    const float stripeX0 = l.card.x0 + stripeInsetX;
    const float stripeY0 = l.card.y0 + stripeInsetY;
    const float stripeY1 = std::max(stripeY0 + stripeW, l.card.y1 - stripeInsetY);
    mb.rect(stripeX0, stripeY0, stripeX0 + stripeW, stripeY1, accentCol, stripeW * 0.5f);

    // 3. Tone icon centered in the left column between the accent pill and text column.
    const float iconCx = l.card.x0 + dip(30.5f, s);
    const float iconCy = (l.card.y0 + l.card.y1) * 0.5f;
    drawToastToneIcon(mb, toast.tone, iconCx, iconCy, dip(11.0f, s), accentCol, s);

    // 4. Title + optional subtitle text (wrap width & padY match computeToastLayout identically).
    const bool hasSub = !toast.message.empty();
    const float textX = l.card.x0 + dip(TOAST_LEFT_COL_DIP, s);
    const float textRight = l.closeBtn.x0 - dip(TOAST_TEXT_CLOSE_GAP_DIP, s);
    const float textMaxW = std::max(dip(TOAST_MIN_TEXT_W_DIP, s), textRight - textX);
    const UiRect textClip{textX, l.card.y0 + dip(6.0f, s), textRight, l.card.y1 - dip(6.0f, s)};

    const ThemeColor titleCol = withAlphaScale({246, 246, 248, 255}, op);
    const ThemeColor msgCol = withAlphaScale({184, 188, 194, 255}, op);
    if (hasSub) {
        const float topY = l.card.y0 + dip(TOAST_PAD_Y_DIP, s);
        float msgY = topY;
        if (!toast.title.empty()) {
            const float titleH = font.lineHeight(UiFontSize::Medium);
            const std::string t = font.truncateToWidth(toast.title, UiFontSize::Medium, textMaxW);
            mb.text(font, t, UiFontSize::Medium, textX, topY, titleH, false, titleCol, &textClip);
            msgY = topY + titleH + dip(TOAST_GAP_Y_DIP, s);
        }
        mb.paragraph(font, toast.message, UiFontSize::Regular,
                textX, msgY, textMaxW, msgCol, &textClip);
    } else {
        const std::string t = font.truncateToWidth(toast.title, UiFontSize::Regular, textMaxW);
        mb.text(font, t, UiFontSize::Regular, textX, l.card.y0, l.card.height(), true, titleCol, &textClip);
    }

    // 5. Subtle top-right dismiss "X".
    {
        if (toast.closeHovered) {
            mb.rect(l.closeBtn, withAlphaScale({255, 255, 255, 22}, op), dip(4.0f, s));
        }
        const float xcx = (l.closeBtn.x0 + l.closeBtn.x1) * 0.5f;
        const float xcy = (l.closeBtn.y0 + l.closeBtn.y1) * 0.5f;
        const ThemeColor xCol = withAlphaScale(
                toast.closeHovered ? ThemeColor{246, 246, 248, 255} : ThemeColor{136, 140, 148, 255}, op);
        mb.drawCloseX(xcx, xcy, dip(4.2f, s), std::max(1.2f, dip(1.35f, s)), xCol);
    }

    // 6. Crisp 1px outer rounded border around the toast card.
    mb.rect(l.card, cardBorder, rad, std::max(1.0f, dip(1.0f, s)));
}
