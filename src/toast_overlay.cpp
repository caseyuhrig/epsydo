#include "toast_overlay.h"
#include "explorer_window.h"

#include <GLFW/glfw3.h>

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

// =============================================================================
// ToastOverlay
// =============================================================================

void ToastOverlay::show(
        const std::string& title,
        const std::string& message,
        const ModalTone tone,
        const int holdMs,
        const bool playChime) {
    if (title.empty() && message.empty()) return;
    const bool updateInPlace = active_ && !playChime && title_ == title;
    title_ = title;
    message_ = message;
    tone_ = tone;
    active_ = true;
    elapsedMs_ = updateInPlace ? std::min(elapsedMs_, FADE_IN_MS) : 0;
    holdMs_ = std::max(500, holdMs);
    lastTick_ = std::chrono::steady_clock::now();
    hovered_ = false;
    closeHovered_ = false;
}

void ToastOverlay::dismiss() {
    if (!active_ && title_.empty() && message_.empty()) return;
    active_ = false;
    title_.clear();
    message_.clear();
    elapsedMs_ = 0;
    layout_ = {};
    hovered_ = false;
    closeHovered_ = false;
}

bool ToastOverlay::isAnimating(const bool modalBlocking) const {
    if (!isActive() || modalBlocking) return false;
    if (elapsedMs_ < FADE_IN_MS) return true;
    if (!hovered_ && elapsedMs_ >= FADE_IN_MS + holdMs_) return true;
    return false;
}

void ToastOverlay::currentAnim(const float dpi, float& outOpacity, float& outYOffsetPx) const {
    outOpacity = 0.0f;
    outYOffsetPx = 0.0f;
    if (!isActive()) return;

    if (elapsedMs_ < FADE_IN_MS) {
        const float t = std::clamp(
                static_cast<float>(elapsedMs_) / static_cast<float>(FADE_IN_MS), 0.0f, 1.0f);
        const float inv = 1.0f - t;
        const float eased = 1.0f - inv * inv * inv;
        outOpacity = std::max(0.02f, eased);
        outYOffsetPx = (1.0f - eased) * 24.0f * dpi;
        return;
    }

    const int64_t fadeOutStart = FADE_IN_MS + holdMs_;
    if (elapsedMs_ < fadeOutStart) {
        outOpacity = 1.0f;
        outYOffsetPx = 0.0f;
        return;
    }

    const float t = std::clamp(
            static_cast<float>(elapsedMs_ - fadeOutStart) / static_cast<float>(FADE_OUT_MS),
            0.0f, 1.0f);
    const float easeIn = t * t;
    outOpacity = std::clamp(1.0f - easeIn, 0.0f, 1.0f);
    outYOffsetPx = easeIn * 20.0f * dpi;
}

bool ToastOverlay::tick(const bool modalBlocking) {
    if (!isActive()) return false;
    const auto now = std::chrono::steady_clock::now();
    const int64_t dtMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastTick_).count();
    lastTick_ = now;
    if (modalBlocking || dtMs <= 0) return false;

    const int64_t fadeOutStart = FADE_IN_MS + holdMs_;
    const int64_t totalMs = fadeOutStart + FADE_OUT_MS;
    const int64_t prevElapsed = elapsedMs_;

    if (hovered_) {
        if (elapsedMs_ < FADE_IN_MS) {
            elapsedMs_ = std::min(FADE_IN_MS, elapsedMs_ + dtMs);
            return true;
        }
        if (elapsedMs_ >= fadeOutStart) {
            elapsedMs_ = std::max<int64_t>(FADE_IN_MS, fadeOutStart - 1);
            return true;
        }
        return false;
    }

    elapsedMs_ += dtMs;
    if (elapsedMs_ >= totalMs) {
        dismiss();
        return true;
    }
    const bool wasAnimating = (prevElapsed < FADE_IN_MS) || (prevElapsed >= fadeOutStart);
    const bool nowAnimating = (elapsedMs_ < FADE_IN_MS) || (elapsedMs_ >= fadeOutStart);
    return wasAnimating || nowAnimating;
}

bool ToastOverlay::isVisible(const ExplorerWindow& app) const {
    return isActive() && !app.modalActive;
}

bool ToastOverlay::onMouseButton(
        ExplorerWindow& app, const int button, const int action, const int, const double cx, const double cy) {
    if (!isVisible(app) || !layout_.card.valid()) return false;
    if (button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_PRESS &&
        layout_.card.contains(static_cast<float>(cx), static_cast<float>(cy))) {
        app.dismissToast();
        return true;
    }
    return false;
}

bool ToastOverlay::onCursorPos(ExplorerWindow& app, const double cx, const double cy) {
    if (isVisible(app) && layout_.card.valid()) {
        const float mx = static_cast<float>(cx);
        const float my = static_cast<float>(cy);
        const bool overCard = layout_.card.contains(mx, my);
        const bool overClose = layout_.closeBtn.contains(mx, my);
        if (overCard != hovered_ || overClose != closeHovered_) {
            hovered_ = overCard;
            closeHovered_ = overClose;
            app.uiDirty = true;
            app.needsRender = true;
        }
        if (overCard) {
            app.windowHost.setCursorShape(app.activeSlot, platform::CursorShape::Hand);
            return true;
        }
    } else if (hovered_ || closeHovered_) {
        hovered_ = false;
        closeHovered_ = false;
    }
    return false;
}

void ToastOverlay::appendMesh(
        ExplorerWindow& app,
        const int uiOffX, const int uiOffY, const int uiW, const int uiH,
        const float dpi,
        UiFontAtlas& font,
        std::vector<UiVertex>& vertices,
        std::vector<uint32_t>& indices) {
    if (!isVisible(app)) {
        layout_ = {};
        return;
    }
    ToastNotification tn;
    tn.tone = tone_;
    tn.title = title_;
    tn.message = message_;
    currentAnim(dpi, tn.opacity, tn.yOffsetPx);
    tn.closeHovered = closeHovered_;
    const float toastAreaLeft = (app.thumbnailMode && app.explorerChromeVisible && app.explorerRegions.gridRect.valid())
            ? app.explorerRegions.gridRect.x0
            : 0.0f;
    const float toastAreaRight = (app.thumbnailMode && app.explorerChromeVisible && app.explorerRegions.gridRect.valid())
            ? app.explorerRegions.gridRect.x1
            : static_cast<float>(uiW);
    const float bottomMarginPx = (app.thumbnailMode && app.explorerChromeVisible && app.explorerRegions.statusBar.valid())
            ? (app.explorerRegions.statusBar.height() + 18.0f * dpi)
            : (22.0f * dpi);
    const ToastLayout localLayout = computeToastLayout(
            uiW, uiH, dpi, toastAreaLeft, toastAreaRight, bottomMarginPx, tn, font);
    appendToastNotificationMesh(uiW, uiH, dpi, localLayout, tn, font, vertices, indices);
    layout_ = localLayout;
    layout_.card.x0 += static_cast<float>(uiOffX);
    layout_.card.y0 += static_cast<float>(uiOffY);
    layout_.card.x1 += static_cast<float>(uiOffX);
    layout_.card.y1 += static_cast<float>(uiOffY);
    layout_.closeBtn.x0 += static_cast<float>(uiOffX);
    layout_.closeBtn.y0 += static_cast<float>(uiOffY);
    layout_.closeBtn.x1 += static_cast<float>(uiOffX);
    layout_.closeBtn.y1 += static_cast<float>(uiOffY);
}
