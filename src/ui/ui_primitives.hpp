#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

struct UiRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;

    float width() const { return x1 - x0; }
    float height() const { return y1 - y0; }
    bool valid() const { return x1 > x0 && y1 > y0; }
    bool contains(const float px, const float py) const {
        return px >= x0 && px < x1 && py >= y0 && py < y1;
    }
};

struct UiVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
    float u = 0.0f;
    float v = 0.0f;
    float mode = 0.0f;
    float layer = 0.0f;
    float halfW = 0.0f;
    float halfH = 0.0f;
    float radius = 0.0f;
    float stroke = 0.0f;
};

enum class ModalTone {
    Danger,    // Red (Delete / error)
    Positive,  // Green (Rename / success / scan)
    Warning,   // Yellow/Amber (Warning / action required)
    Info,      // Blue/Cyan (Info / neutral notice)
    Custom,    // Purple (Special / custom highlight)
};

struct ModalTonePalette {
    ThemeColor bannerBg;
    ThemeColor accent;       // Used for tilted "!", toast left bar, and toast icon
    ThemeColor bannerShadow;
    ThemeColor cornerFold;
    ThemeColor inputBorder;
    ThemeColor selectionBg;
    ThemeColor btnBg;
    ThemeColor btnHover;
    ThemeColor btnPressed;
    ThemeColor btnBorder;
    ThemeColor btnText;
};

inline ModalTonePalette modalTonePalette(const ModalTone tone) {
    switch (tone) {
        case ModalTone::Danger:
            return {
                {154, 34, 34, 255},
                {238, 52, 52, 255},
                {96, 16, 16, 180},
                {202, 58, 58, 255},
                {196, 62, 62, 255},
                {196, 48, 48, 125},
                {64, 22, 25, 255},
                {82, 26, 30, 255},
                {54, 18, 20, 255},
                {104, 38, 42, 255},
                {255, 74, 74, 255},
            };
        case ModalTone::Positive:
            return {
                {28, 108, 46, 255},
                {62, 196, 86, 255},
                {14, 62, 24, 180},
                {46, 146, 68, 255},
                {54, 162, 74, 255},
                {42, 132, 62, 145},
                {42, 126, 48, 255},
                {52, 146, 58, 255},
                {32, 98, 38, 255},
                {66, 166, 72, 255},
                {255, 255, 255, 255},
            };
        case ModalTone::Warning:
            return {
                {146, 104, 18, 255},
                {242, 186, 46, 255},
                {92, 62, 8, 180},
                {194, 144, 34, 255},
                {210, 158, 38, 255},
                {190, 142, 28, 135},
                {164, 118, 22, 255},
                {188, 136, 28, 255},
                {134, 96, 16, 255},
                {214, 160, 42, 255},
                {255, 255, 255, 255},
            };
        case ModalTone::Info:
            return {
                {24, 96, 146, 255},
                {48, 174, 238, 255},
                {12, 54, 88, 180},
                {42, 134, 188, 255},
                {46, 152, 214, 255},
                {36, 128, 184, 140},
                {32, 118, 174, 255},
                {42, 138, 198, 255},
                {24, 94, 142, 255},
                {64, 160, 222, 255},
                {255, 255, 255, 255},
            };
        case ModalTone::Custom:
            return {
                {96, 46, 148, 255},
                {174, 106, 238, 255},
                {56, 24, 92, 180},
                {132, 72, 190, 255},
                {150, 88, 212, 255},
                {128, 66, 188, 140},
                {112, 56, 168, 255},
                {132, 68, 194, 255},
                {88, 42, 136, 255},
                {156, 94, 216, 255},
                {255, 255, 255, 255},
            };
    }
    return modalTonePalette(ModalTone::Info);
}

inline ThemeColor withAlphaScale(ThemeColor c, const float scale) {
    c.a = static_cast<uint8_t>(std::clamp(std::lround(static_cast<float>(c.a) * scale), 0L, 255L));
    return c;
}

inline float dip(const float v, const float scale) {
    return std::round(v * scale);
}

class UiMeshBuilder {
public:
    float invHalfW = 1.0f;
    float invHalfH = 1.0f;
    std::vector<UiVertex>& verts;
    std::vector<uint32_t>& idxs;
    std::vector<UiGlyphQuad> scratchQuads;

    UiMeshBuilder(const int fbW, const int fbH, std::vector<UiVertex>& v, std::vector<uint32_t>& i)
        : invHalfW(fbW > 0 ? 2.0f / static_cast<float>(fbW) : 1.0f),
          invHalfH(fbH > 0 ? 2.0f / static_cast<float>(fbH) : 1.0f),
          verts(v),
          idxs(i) {
        scratchQuads.reserve(128);
    }

    float ndcX(const float px) const { return px * invHalfW - 1.0f; }
    float ndcY(const float py) const { return 1.0f - py * invHalfH; }

    void pushQuad(const UiVertex& v0, const UiVertex& v1, const UiVertex& v2, const UiVertex& v3) {
        const auto base = static_cast<uint32_t>(verts.size());
        verts.push_back(v0);
        verts.push_back(v1);
        verts.push_back(v2);
        verts.push_back(v3);
        idxs.push_back(base + 0);
        idxs.push_back(base + 1);
        idxs.push_back(base + 2);
        idxs.push_back(base + 0);
        idxs.push_back(base + 2);
        idxs.push_back(base + 3);
    }

    void solidQuad(
            const float x0, const float y0,
            const float x1, const float y1,
            const float x2, const float y2,
            const float x3, const float y3,
            const ThemeColor c) {
        if (c.a == 0) return;
        const float rf = c.rf(), gf = c.gf(), bf = c.bf(), af = c.af();
        const UiVertex v0{ndcX(x0), ndcY(y0), 0.0f, rf, gf, bf, af, 0, 0, 0, 0, 0, 0, 0, 0};
        const UiVertex v1{ndcX(x1), ndcY(y1), 0.0f, rf, gf, bf, af, 0, 0, 0, 0, 0, 0, 0, 0};
        const UiVertex v2{ndcX(x2), ndcY(y2), 0.0f, rf, gf, bf, af, 0, 0, 0, 0, 0, 0, 0, 0};
        const UiVertex v3{ndcX(x3), ndcY(y3), 0.0f, rf, gf, bf, af, 0, 0, 0, 0, 0, 0, 0, 0};
        pushQuad(v0, v1, v2, v3);
    }

    void rect(const float x0, const float y0, const float x1, const float y1,
              const ThemeColor c, const float radius = 0.0f, const float stroke = 0.0f) {
        if (x1 <= x0 || y1 <= y0 || c.a == 0) return;
        const float hw = (x1 - x0) * 0.5f;
        const float hh = (y1 - y0) * 0.5f;
        const float rf = c.rf(), gf = c.gf(), bf = c.bf(), af = c.af();
        const UiVertex v0{ndcX(x0), ndcY(y0), 0.0f, rf, gf, bf, af, -hw, -hh, 0.0f, 0.0f, hw, hh, radius, stroke};
        const UiVertex v1{ndcX(x1), ndcY(y0), 0.0f, rf, gf, bf, af,  hw, -hh, 0.0f, 0.0f, hw, hh, radius, stroke};
        const UiVertex v2{ndcX(x1), ndcY(y1), 0.0f, rf, gf, bf, af,  hw,  hh, 0.0f, 0.0f, hw, hh, radius, stroke};
        const UiVertex v3{ndcX(x0), ndcY(y1), 0.0f, rf, gf, bf, af, -hw,  hh, 0.0f, 0.0f, hw, hh, radius, stroke};
        pushQuad(v0, v1, v2, v3);
    }

    void rect(const UiRect& r, const ThemeColor c, const float radius = 0.0f, const float stroke = 0.0f) {
        rect(r.x0, r.y0, r.x1, r.y1, c, radius, stroke);
    }

    void rectClipped(const float x0, const float y0, const float x1, const float y1,
                     const ThemeColor c, const UiRect& clip,
                     const float radius = 0.0f, const float stroke = 0.0f) {
        if (x1 <= x0 || y1 <= y0 || c.a == 0) return;
        const float cx0 = std::max(x0, clip.x0);
        const float cy0 = std::max(y0, clip.y0);
        const float cx1 = std::min(x1, clip.x1);
        const float cy1 = std::min(y1, clip.y1);
        if (cx1 <= cx0 || cy1 <= cy0) return;
        const float cx = (x0 + x1) * 0.5f;
        const float cy = (y0 + y1) * 0.5f;
        const float hw = (x1 - x0) * 0.5f;
        const float hh = (y1 - y0) * 0.5f;
        const float rf = c.rf(), gf = c.gf(), bf = c.bf(), af = c.af();
        const UiVertex v0{ndcX(cx0), ndcY(cy0), 0.0f, rf, gf, bf, af, cx0 - cx, cy0 - cy, 0.0f, 0.0f, hw, hh, radius, stroke};
        const UiVertex v1{ndcX(cx1), ndcY(cy0), 0.0f, rf, gf, bf, af, cx1 - cx, cy0 - cy, 0.0f, 0.0f, hw, hh, radius, stroke};
        const UiVertex v2{ndcX(cx1), ndcY(cy1), 0.0f, rf, gf, bf, af, cx1 - cx, cy1 - cy, 0.0f, 0.0f, hw, hh, radius, stroke};
        const UiVertex v3{ndcX(cx0), ndcY(cy1), 0.0f, rf, gf, bf, af, cx0 - cx, cy1 - cy, 0.0f, 0.0f, hw, hh, radius, stroke};
        pushQuad(v0, v1, v2, v3);
    }

    void rectClipped(const UiRect& r, const ThemeColor c, const UiRect& clip,
                     const float radius = 0.0f, const float stroke = 0.0f) {
        rectClipped(r.x0, r.y0, r.x1, r.y1, c, clip, radius, stroke);
    }

    void softShadow(const UiRect& r, const float offsetX, const float offsetY,
                    const float radius, const float blurPx, const ThemeColor c) {
        if (!r.valid() || c.a == 0 || blurPx <= 0.5f) return;
        const float hw = r.width() * 0.5f;
        const float hh = r.height() * 0.5f;
        const float cx = (r.x0 + r.x1) * 0.5f + offsetX;
        const float cy = (r.y0 + r.y1) * 0.5f + offsetY;
        const float qhw = hw + blurPx;
        const float qhh = hh + blurPx;
        const float rf = c.rf(), gf = c.gf(), bf = c.bf(), af = c.af();
        const UiVertex v0{ndcX(cx - qhw), ndcY(cy - qhh), 0.0f, rf, gf, bf, af, -qhw, -qhh, 0.0f, 0.0f, hw, hh, radius, -blurPx};
        const UiVertex v1{ndcX(cx + qhw), ndcY(cy - qhh), 0.0f, rf, gf, bf, af,  qhw, -qhh, 0.0f, 0.0f, hw, hh, radius, -blurPx};
        const UiVertex v2{ndcX(cx + qhw), ndcY(cy + qhh), 0.0f, rf, gf, bf, af,  qhw,  qhh, 0.0f, 0.0f, hw, hh, radius, -blurPx};
        const UiVertex v3{ndcX(cx - qhw), ndcY(cy + qhh), 0.0f, rf, gf, bf, af, -qhw,  qhh, 0.0f, 0.0f, hw, hh, radius, -blurPx};
        pushQuad(v0, v1, v2, v3);
    }

    void line(const float x0, const float y0, const float x1, const float y1,
              const float thickness, const ThemeColor c) {
        if (c.a == 0) return;
        const float dx = x1 - x0;
        const float dy = y1 - y0;
        const float len = std::hypot(dx, dy);
        if (len < 0.01f) return;
        const float nx = (-dy / len) * (thickness * 0.5f);
        const float ny = ( dx / len) * (thickness * 0.5f);
        solidQuad(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c);
    }

    void iconQuad(const float x0, const float y0, const float x1, const float y1,
                  const int layer, const ThemeColor tint = {255, 255, 255, 255}) {
        if (layer < 0 || x1 <= x0 || y1 <= y0 || tint.a == 0) return;
        const float rf = tint.rf(), gf = tint.gf(), bf = tint.bf(), af = tint.af();
        const float lf = static_cast<float>(layer);
        const UiVertex v0{ndcX(x0), ndcY(y0), 0.0f, rf, gf, bf, af, 0.0f, 0.0f, 2.0f, lf, 0, 0, 0, 0};
        const UiVertex v1{ndcX(x1), ndcY(y0), 0.0f, rf, gf, bf, af, 1.0f, 0.0f, 2.0f, lf, 0, 0, 0, 0};
        const UiVertex v2{ndcX(x1), ndcY(y1), 0.0f, rf, gf, bf, af, 1.0f, 1.0f, 2.0f, lf, 0, 0, 0, 0};
        const UiVertex v3{ndcX(x0), ndcY(y1), 0.0f, rf, gf, bf, af, 0.0f, 1.0f, 2.0f, lf, 0, 0, 0, 0};
        pushQuad(v0, v1, v2, v3);
    }

    void emitGlyphQuads(const std::vector<UiGlyphQuad>& quads, const ThemeColor c,
                        const UiRect* clip = nullptr) {
        if (c.a == 0) return;
        const float rf = c.rf(), gf = c.gf(), bf = c.bf(), af = c.af();
        for (const UiGlyphQuad& q : quads) {
            float x0 = q.x0, y0 = q.y0, x1 = q.x1, y1 = q.y1;
            float u0 = q.u0, v0 = q.v0, u1 = q.u1, v1 = q.v1;
            if (clip != nullptr) {
                if (x1 <= clip->x0 || x0 >= clip->x1 || y1 <= clip->y0 || y0 >= clip->y1) continue;
                const float gw = std::max(1.0f, x1 - x0);
                const float gh = std::max(1.0f, y1 - y0);
                if (x0 < clip->x0) { u0 += (clip->x0 - x0) / gw * (u1 - u0); x0 = clip->x0; }
                if (x1 > clip->x1) { u1 -= (x1 - clip->x1) / gw * (u1 - u0); x1 = clip->x1; }
                if (y0 < clip->y0) { v0 += (clip->y0 - y0) / gh * (v1 - v0); y0 = clip->y0; }
                if (y1 > clip->y1) { v1 -= (y1 - clip->y1) / gh * (v1 - v0); y1 = clip->y1; }
            }
            const UiVertex a{ndcX(x0), ndcY(y0), 0.0f, rf, gf, bf, af, u0, v0, 1.0f, 0.0f, 0, 0, 0, 0};
            const UiVertex b{ndcX(x1), ndcY(y0), 0.0f, rf, gf, bf, af, u1, v0, 1.0f, 0.0f, 0, 0, 0, 0};
            const UiVertex d{ndcX(x1), ndcY(y1), 0.0f, rf, gf, bf, af, u1, v1, 1.0f, 0.0f, 0, 0, 0, 0};
            const UiVertex e{ndcX(x0), ndcY(y1), 0.0f, rf, gf, bf, af, u0, v1, 1.0f, 0.0f, 0, 0, 0, 0};
            pushQuad(a, b, d, e);
        }
    }

    void text(UiFontAtlas& font, const std::string& str, const UiFontSize sz,
              const float x, const float y, const float boxH, const bool vCenter,
              const ThemeColor c, const UiRect* clip = nullptr) {
        if (str.empty() || c.a == 0) return;
        scratchQuads.clear();
        font.layoutText(str, sz, x, y, boxH, vCenter, scratchQuads);
        emitGlyphQuads(scratchQuads, c, clip);
    }

    void iconGlyph(UiFontAtlas& font, const uint32_t cp, const float pxSize,
                   const float cx, const float cy, const ThemeColor c,
                   const UiRect* clip = nullptr) {
        if (c.a == 0) return;
        scratchQuads.clear();
        font.layoutIconGlyph(cp, pxSize, cx, cy, scratchQuads);
        emitGlyphQuads(scratchQuads, c, clip);
    }

    float paragraph(UiFontAtlas& font, const std::string& str, const UiFontSize sz,
                    const float x, const float y, const float maxW,
                    const ThemeColor c, const UiRect* clip = nullptr) {
        if (str.empty() || c.a == 0) return 0.0f;
        scratchQuads.clear();
        const float h = font.layoutParagraph(str, sz, x, y, maxW, scratchQuads);
        emitGlyphQuads(scratchQuads, c, clip);
        return h;
    }

    // Shared crisp vector glyphs used by scrollbars, chrome, and toast dismiss controls.
    void drawCloseX(const float cx, const float cy, const float half, const float stroke, const ThemeColor c) {
        line(cx - half, cy - half, cx + half, cy + half, stroke, c);
        line(cx + half, cy - half, cx - half, cy + half, stroke, c);
    }

    void drawChevronDown(const float cx, const float cy, const float r, const float stroke, const ThemeColor c) {
        line(cx - r * 0.85f, cy - r * 0.35f, cx, cy + r * 0.45f, stroke, c);
        line(cx, cy + r * 0.45f, cx + r * 0.85f, cy - r * 0.35f, stroke, c);
    }

    void drawChevronUp(const float cx, const float cy, const float r, const float stroke, const ThemeColor c) {
        line(cx - r * 0.85f, cy + r * 0.35f, cx, cy - r * 0.45f, stroke, c);
        line(cx, cy - r * 0.45f, cx + r * 0.85f, cy + r * 0.35f, stroke, c);
    }

    void drawChevronRight(const float cx, const float cy, const float r, const float stroke, const ThemeColor c) {
        line(cx - r * 0.45f, cy - r * 0.85f, cx + r * 0.45f, cy, stroke, c);
        line(cx + r * 0.45f, cy, cx - r * 0.45f, cy + r * 0.85f, stroke, c);
    }

    void drawPlus(const float cx, const float cy, const float half, const float stroke, const ThemeColor c) {
        rect(cx - half, cy - stroke * 0.5f, cx + half, cy + stroke * 0.5f, c);
        rect(cx - stroke * 0.5f, cy - half, cx + stroke * 0.5f, cy + half, c);
    }

    void drawArrowLeft(const float cx, const float cy, const float r, const float stroke, const ThemeColor c) {
        line(cx - r, cy, cx + r, cy, stroke, c);
        line(cx - r, cy, cx - r * 0.1f, cy - r * 0.85f, stroke, c);
        line(cx - r, cy, cx - r * 0.1f, cy + r * 0.85f, stroke, c);
    }

    void drawArrowRight(const float cx, const float cy, const float r, const float stroke, const ThemeColor c) {
        line(cx - r, cy, cx + r, cy, stroke, c);
        line(cx + r, cy, cx + r * 0.1f, cy - r * 0.85f, stroke, c);
        line(cx + r, cy, cx + r * 0.1f, cy + r * 0.85f, stroke, c);
    }

    void drawArrowUp(const float cx, const float cy, const float r, const float stroke, const ThemeColor c) {
        line(cx, cy - r, cx, cy + r, stroke, c);
        line(cx, cy - r, cx - r * 0.85f, cy - r * 0.1f, stroke, c);
        line(cx, cy - r, cx + r * 0.85f, cy - r * 0.1f, stroke, c);
    }

    void drawRefresh(const float cx, const float cy, const float r, const float stroke, const ThemeColor c) {
        constexpr int SEGMENTS = 16;
        constexpr float startAng = -0.35f;
        constexpr float endAng = -5.25f;
        for (int i = 0; i < SEGMENTS; i++) {
            const float t0 = startAng + (endAng - startAng) * (static_cast<float>(i) / SEGMENTS);
            const float t1 = startAng + (endAng - startAng) * (static_cast<float>(i + 1) / SEGMENTS);
            line(cx + std::cos(t0) * r, cy + std::sin(t0) * r,
                 cx + std::cos(t1) * r, cy + std::sin(t1) * r, stroke, c);
        }
        const float tipX = cx + std::cos(startAng) * r;
        const float tipY = cy + std::sin(startAng) * r;
        line(tipX, tipY, tipX - r * 0.45f, tipY - r * 0.15f, stroke, c);
        line(tipX, tipY, tipX - r * 0.05f, tipY - r * 0.50f, stroke, c);
    }

    void drawMagnifier(const float cx, const float cy, const float r, const float stroke, const ThemeColor c) {
        const float cr = r * 0.68f;
        const float ccx = cx - r * 0.15f;
        const float ccy = cy - r * 0.15f;
        rect(ccx - cr, ccy - cr, ccx + cr, ccy + cr, c, cr, stroke);
        line(ccx + cr * 0.68f, ccy + cr * 0.68f, cx + r * 0.92f, cy + r * 0.92f, stroke * 1.15f, c);
    }

    void drawPin(const float cx, const float cy, const float r, const float stroke, const ThemeColor c) {
        line(cx - r * 0.1f, cy - r * 0.75f, cx + r * 0.75f, cy + r * 0.1f, stroke * 1.1f, c);
        line(cx + r * 0.35f, cy - r * 0.35f, cx - r * 0.25f, cy + r * 0.25f, stroke * 1.6f, c);
        line(cx - r * 0.25f, cy + r * 0.25f, cx - r * 0.80f, cy + r * 0.80f, stroke, c);
    }
};

enum class UiScrollbarPart {
    None,
    Up,
    Down,
    Track,
};

// Reusable slim Windows 11-style vertical scrollbar (up/down arrows + rounded thumb, no track fill).
struct UiScrollbar {
    UiRect up;
    UiRect down;
    UiRect track;
    UiRect thumb;

    bool valid() const { return track.valid() && thumb.valid(); }

    void clear() {
        up = {};
        down = {};
        track = {};
        thumb = {};
    }

    void compute(const UiRect& container, const float dpiScale,
                 const double scrollY, const double maxScrollY, const double viewportH) {
        clear();
        if (maxScrollY <= 0.5 || !container.valid()) return;

        const float sbZoneW = dip(12.0f, dpiScale);
        const float arrowH = dip(12.0f, dpiScale);
        const float sbPad = dip(2.0f, dpiScale);
        const float x1 = container.x1 - sbPad;
        const float x0 = x1 - sbZoneW;
        const float y0 = container.y0 + dip(4.0f, dpiScale);
        const float y1 = container.y1 - dip(4.0f, dpiScale);
        const float trackY0 = y0 + arrowH + dip(2.0f, dpiScale);
        const float trackY1 = y1 - arrowH - dip(2.0f, dpiScale);
        if (trackY1 <= trackY0) return;

        up = {x0, y0, x1, y0 + arrowH};
        down = {x0, y1 - arrowH, x1, y1};
        track = {x0, trackY0, x1, trackY1};

        const float trackH = trackY1 - trackY0;
        const double safeViewportH = std::max(1.0, viewportH);
        const double contentH = maxScrollY + safeViewportH;
        const float minThumbH = std::min(dip(24.0f, dpiScale), trackH);
        const float thumbH = std::clamp(
                static_cast<float>(trackH * (safeViewportH / contentH)),
                minThumbH, trackH);
        const float frac = static_cast<float>(std::clamp(scrollY / maxScrollY, 0.0, 1.0));
        const float ty0 = track.y0 + frac * (trackH - thumbH);
        thumb = {x0, ty0, x1, ty0 + thumbH};
    }

    UiScrollbarPart hitTest(const float px, const float py) const {
        if (up.valid() && up.contains(px, py)) return UiScrollbarPart::Up;
        if (down.valid() && down.contains(px, py)) return UiScrollbarPart::Down;
        if (track.valid() && track.contains(px, py)) return UiScrollbarPart::Track;
        return UiScrollbarPart::None;
    }

    void draw(UiMeshBuilder& mb, UiFontAtlas& font, const Theme& theme,
              const float dpiScale, const bool dragging, const UiScrollbarPart hoveredPart) const {
        if (!valid()) return;
        const bool hot = dragging || hoveredPart != UiScrollbarPart::None;
        const ThemeColor sbCol = hot ? theme.scrollbarThumbHover : theme.scrollbarThumb;
        const float pillW = hot ? dip(5.0f, dpiScale) : dip(3.0f, dpiScale);
        const float cx = (thumb.x0 + thumb.x1) * 0.5f;
        mb.rect(cx - pillW * 0.5f, thumb.y0,
                cx + pillW * 0.5f, thumb.y1, sbCol, pillW * 0.5f);

        const float upCx = (up.x0 + up.x1) * 0.5f;
        const float upCy = (up.y0 + up.y1) * 0.5f;
        const float dnCx = (down.x0 + down.x1) * 0.5f;
        const float dnCy = (down.y0 + down.y1) * 0.5f;
        const ThemeColor upCol = (hoveredPart == UiScrollbarPart::Up) ? theme.textPrimary : sbCol;
        const ThemeColor dnCol = (hoveredPart == UiScrollbarPart::Down) ? theme.textPrimary : sbCol;
        if (font.hasIconFont()) {
            mb.iconGlyph(font, 0xEDDB, dip(7.5f, dpiScale), upCx, upCy, upCol);
            mb.iconGlyph(font, 0xEDDC, dip(7.5f, dpiScale), dnCx, dnCy, dnCol);
        } else {
            const float stroke1 = std::max(1.0f, std::round(1.1f * dpiScale));
            mb.drawChevronDown(dnCx, dnCy, dip(2.8f, dpiScale), stroke1, dnCol);
            mb.drawChevronUp(upCx, upCy, dip(2.8f, dpiScale), stroke1, upCol);
        }
    }
};
