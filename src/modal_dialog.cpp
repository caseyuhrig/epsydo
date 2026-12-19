#include "modal_dialog.h"

#include <algorithm>
#include <cmath>

namespace {

float dip(const float v, const float scale) {
    return std::round(v * scale);
}

size_t prevUtf8Char(const std::string& s, size_t idx) {
    if (idx == 0) return 0;
    idx = std::min(idx, s.size());
    do {
        idx--;
    } while (idx > 0 && (static_cast<unsigned char>(s[idx]) & 0xC0u) == 0x80u);
    return idx;
}

size_t nextUtf8Char(const std::string& s, size_t idx) {
    if (idx >= s.size()) return s.size();
    do {
        idx++;
    } while (idx < s.size() && (static_cast<unsigned char>(s[idx]) & 0xC0u) == 0x80u);
    return idx;
}

struct ModalMeshBuilder {
    float invHalfW = 1.0f;
    float invHalfH = 1.0f;
    std::vector<UiVertex>& verts;
    std::vector<uint32_t>& idxs;

    ModalMeshBuilder(const int fbW, const int fbH, std::vector<UiVertex>& v, std::vector<uint32_t>& i)
        : invHalfW(fbW > 0 ? 2.0f / static_cast<float>(fbW) : 1.0f),
          invHalfH(fbH > 0 ? 2.0f / static_cast<float>(fbH) : 1.0f),
          verts(v),
          idxs(i) {}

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

    void softShadow(const UiRect& r, const float offsetX, const float offsetY,
                    const float radius, const float blurPx, const ThemeColor c) {
        if (!r.valid() || blurPx <= 0.5f || c.a == 0) return;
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

    void emitQuads(const std::vector<UiGlyphQuad>& quads, const ThemeColor c, const UiRect* clip = nullptr) {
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
        std::vector<UiGlyphQuad> quads;
        quads.reserve(str.size());
        font.layoutText(str, sz, x, y, boxH, vCenter, quads);
        emitQuads(quads, c, clip);
    }

    float paragraph(UiFontAtlas& font, const std::string& str, const UiFontSize sz,
                    const float x, const float y, const float maxW,
                    const ThemeColor c, const UiRect* clip = nullptr) {
        if (str.empty() || c.a == 0) return 0.0f;
        std::vector<UiGlyphQuad> quads;
        const float h = font.layoutParagraph(str, sz, x, y, maxW, quads);
        emitQuads(quads, c, clip);
        return h;
    }

    // Draws a tilted tapered exclamation mark "!" centered at (cx, cy) inside the slanted banner.
    void drawTiltedExclamation(
            const float cx, const float cy, const float h,
            const ThemeColor mainCol, const ThemeColor shadowCol, const float s) {
        // Angle ~18 degrees clockwise so the top leans right, matching the reference banner.
        const float angle = 0.31f;
        const float ca = std::cos(angle);
        const float sa = std::sin(angle);
        auto rot = [&](const float lx, const float ly, const float ox, const float oy, float& rx, float& ry) {
            rx = cx + ox + lx * ca - ly * sa;
            ry = cy + oy + lx * sa + ly * ca;
        };

        auto drawAt = [&](const float ox, const float oy, const ThemeColor c) {
            // Tapered top wedge bar: wider at top, narrower at bottom.
            const float topW = h * 0.16f;
            const float botW = h * 0.095f;
            const float topY = -h * 0.48f;
            const float botY = h * 0.14f;
            float x0, y0, x1, y1, x2, y2, x3, y3;
            rot(-topW, topY, ox, oy, x0, y0);
            rot( topW, topY, ox, oy, x1, y1);
            rot( botW, botY, ox, oy, x2, y2);
            rot(-botW, botY, ox, oy, x3, y3);
            solidQuad(x0, y0, x1, y1, x2, y2, x3, y3, c);

            // Round dot beneath the wedge bar.
            float dcx, dcy;
            rot(0.0f, h * 0.34f, ox, oy, dcx, dcy);
            const float dr = h * 0.125f;
            rect(dcx - dr, dcy - dr, dcx + dr, dcy + dr, c, dr);
        };

        drawAt(dip(2.0f, s), dip(2.5f, s), shadowCol);
        drawAt(0.0f, 0.0f, mainCol);
    }
};

}  // namespace

void ModalDialogState::init(ModalDialogConfig cfg) {
    config = std::move(cfg);
    inputText = config.initialInput;
    errorText.clear();
    hovered = ModalHitId::None;
    pressed = ModalHitId::None;
    draggingSelection = false;
    finished = false;
    accepted = false;

    if (config.hasInput) {
        selAnchor = 0;
        caretPos = inputText.size();
        if (config.selectStemOnly) {
            const size_t dot = inputText.rfind('.');
            if (dot != std::string::npos && dot > 0) {
                caretPos = dot;
            }
        }
    } else {
        selAnchor = 0;
        caretPos = 0;
    }
    resetBlink();
}

std::string ModalDialogState::selectedText() const {
    if (!hasSelection()) return {};
    return inputText.substr(selStart(), selEnd() - selStart());
}

void ModalDialogState::resetBlink() {
    caretBlinkEpoch = std::chrono::steady_clock::now();
}

void ModalDialogState::selectAll() {
    selAnchor = 0;
    caretPos = inputText.size();
    resetBlink();
}

void ModalDialogState::clearSelectionTo(const size_t pos) {
    caretPos = std::min(pos, inputText.size());
    selAnchor = caretPos;
    resetBlink();
}

void ModalDialogState::deleteSelection() {
    if (!hasSelection()) return;
    const size_t a = selStart();
    const size_t b = selEnd();
    inputText.erase(a, b - a);
    caretPos = a;
    selAnchor = a;
    errorText.clear();
    resetBlink();
}

void ModalDialogState::insertUtf8(const std::string& utf8) {
    if (utf8.empty()) return;
    if (hasSelection()) deleteSelection();
    inputText.insert(caretPos, utf8);
    caretPos += utf8.size();
    selAnchor = caretPos;
    errorText.clear();
    resetBlink();
}

void ModalDialogState::backspace() {
    if (hasSelection()) {
        deleteSelection();
        return;
    }
    if (caretPos == 0) return;
    const size_t prev = prevUtf8Char(inputText, caretPos);
    inputText.erase(prev, caretPos - prev);
    caretPos = prev;
    selAnchor = prev;
    errorText.clear();
    resetBlink();
}

void ModalDialogState::deleteForward() {
    if (hasSelection()) {
        deleteSelection();
        return;
    }
    if (caretPos >= inputText.size()) return;
    const size_t next = nextUtf8Char(inputText, caretPos);
    inputText.erase(caretPos, next - caretPos);
    selAnchor = caretPos;
    errorText.clear();
    resetBlink();
}

void ModalDialogState::moveLeft(const bool shift) {
    if (!shift && hasSelection()) {
        clearSelectionTo(selStart());
        return;
    }
    caretPos = prevUtf8Char(inputText, caretPos);
    if (!shift) selAnchor = caretPos;
    resetBlink();
}

void ModalDialogState::moveRight(const bool shift) {
    if (!shift && hasSelection()) {
        clearSelectionTo(selEnd());
        return;
    }
    caretPos = nextUtf8Char(inputText, caretPos);
    if (!shift) selAnchor = caretPos;
    resetBlink();
}

void ModalDialogState::moveHome(const bool shift) {
    caretPos = 0;
    if (!shift) selAnchor = 0;
    resetBlink();
}

void ModalDialogState::moveEnd(const bool shift) {
    caretPos = inputText.size();
    if (!shift) selAnchor = caretPos;
    resetBlink();
}

size_t ModalDialogState::byteIndexForInputX(
        const ModalDialogLayout& layout, UiFontAtlas& font, const float clientX) const {
    const float padX = dip(10.0f, layout.dpiScale);
    const float relX = clientX - (layout.inputBox.x0 + padX);
    if (relX <= 0.0f || inputText.empty()) return 0;

    size_t bestIdx = 0;
    float bestDist = relX;
    size_t idx = 0;
    while (idx < inputText.size()) {
        const size_t next = nextUtf8Char(inputText, idx);
        const float w = font.measureWidth(inputText.substr(0, next), UiFontSize::Regular);
        const float dist = std::abs(w - relX);
        if (dist < bestDist) {
            bestDist = dist;
            bestIdx = next;
        }
        idx = next;
    }
    return bestIdx;
}

ModalDialogLayout computeModalDialogLayout(
        const int fbWidth, const int fbHeight, const float dpiScale,
        const ModalDialogState& state,
        UiFontAtlas& font) {
    ModalDialogLayout l;
    l.fbWidth = fbWidth;
    l.fbHeight = fbHeight;
    l.dpiScale = std::clamp(dpiScale, 1.0f, 3.0f);
    const float s = l.dpiScale;

    const float maxCardW = std::max(dip(300.0f, s), static_cast<float>(fbWidth) - dip(48.0f, s));
    const float cardW = std::min(dip(480.0f, s), maxCardW);
    const float bannerW = dip(104.0f, s);
    const float contentPadX = dip(20.0f, s);
    const float contentPadTop = dip(20.0f, s);
    const float contentPadBot = dip(18.0f, s);
    const float contentW = std::max(dip(160.0f, s), cardW - bannerW - contentPadX * 2.0f);

    // Estimate wrapped message height accurately via Cobbletext layoutParagraph.
    float msgH = 0.0f;
    if (!state.config.message.empty()) {
        std::vector<UiGlyphQuad> dummy;
        msgH = font.layoutParagraph(state.config.message, UiFontSize::Regular, 0.0f, 0.0f, contentW, dummy);
    }

    const float titleH = font.lineHeight(UiFontSize::Medium);
    const float inputH = state.config.hasInput ? dip(34.0f, s) : 0.0f;
    const float inputGap = state.config.hasInput ? dip(12.0f, s) : 0.0f;
    const float errH = (!state.errorText.empty()) ? (font.lineHeight(UiFontSize::Small) + dip(6.0f, s)) : 0.0f;
    const float msgGap = msgH > 0.0f ? dip(8.0f, s) : 0.0f;

    const float topBodyH = std::max(
            dip(116.0f, s),
            contentPadTop + titleH + msgGap + msgH + inputGap + inputH + errH + contentPadBot);
    const float footerH = dip(58.0f, s);
    const float cardH = std::min(topBodyH + footerH, std::max(dip(160.0f, s), static_cast<float>(fbHeight) - dip(40.0f, s)));

    const float cardX0 = std::round((static_cast<float>(fbWidth) - cardW) * 0.5f);
    const float cardY0 = std::round((static_cast<float>(fbHeight) - cardH) * 0.5f);
    l.card = {cardX0, cardY0, cardX0 + cardW, cardY0 + cardH};
    l.footer = {l.card.x0, l.card.y1 - footerH, l.card.x1, l.card.y1};
    l.bannerArea = {l.card.x0, l.card.y0, l.card.x0 + bannerW, l.footer.y0};
    l.contentArea = {l.bannerArea.x1 + contentPadX, l.card.y0 + contentPadTop,
                     l.card.x1 - contentPadX, l.footer.y0 - contentPadBot};

    if (state.config.hasInput) {
        const float iy0 = l.contentArea.y0 + titleH + msgGap + msgH + inputGap;
        l.inputBox = {l.contentArea.x0, iy0, l.contentArea.x1, iy0 + inputH};
    }

    // Buttons right-aligned in the footer band (Cancel on left, Confirm on right — matching reference!).
    const float btnH = dip(34.0f, s);
    const float btnGap = dip(10.0f, s);
    const float btnPadRight = dip(18.0f, s);
    const float btnCy = (l.footer.y0 + l.footer.y1) * 0.5f;
    const float confirmW = std::max(dip(96.0f, s),
            font.measureWidth(state.config.confirmLabel, UiFontSize::Regular) + dip(36.0f, s));
    const float cancelW = std::max(dip(84.0f, s),
            font.measureWidth(state.config.cancelLabel, UiFontSize::Regular) + dip(32.0f, s));

    l.confirmBtn = {
        l.footer.x1 - btnPadRight - confirmW, btnCy - btnH * 0.5f,
        l.footer.x1 - btnPadRight, btnCy + btnH * 0.5f
    };
    l.cancelBtn = {
        l.confirmBtn.x0 - btnGap - cancelW, btnCy - btnH * 0.5f,
        l.confirmBtn.x0 - btnGap, btnCy + btnH * 0.5f
    };

    return l;
}

ModalHitId hitTestModalDialog(
        const ModalDialogLayout& l,
        const ModalDialogState& state,
        const float px, const float py) {
    if (l.confirmBtn.contains(px, py)) return ModalHitId::ConfirmButton;
    if (l.cancelBtn.contains(px, py)) return ModalHitId::CancelButton;
    if (state.config.hasInput && l.inputBox.contains(px, py)) return ModalHitId::InputBox;
    if (l.card.contains(px, py)) return ModalHitId::Card;
    return ModalHitId::Scrim;
}

void appendModalDialogMesh(
        const ModalDialogLayout& l,
        const ExplorerTheme& theme,
        const ModalDialogState& state,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices) {
    if (l.fbWidth <= 0 || l.fbHeight <= 0 || !l.card.valid()) return;
    ModalMeshBuilder mb(l.fbWidth, l.fbHeight, outVertices, outIndices);
    const float s = l.dpiScale;
    const float cardRad = dip(10.0f, s);
    const float btnRad = dip(7.0f, s);
    const bool danger = (state.config.tone == ModalTone::Danger);

    // 1. Translucent dark scrim over the entire window.
    mb.rect(0.0f, 0.0f, static_cast<float>(l.fbWidth), static_cast<float>(l.fbHeight), {0, 0, 0, 150});

    // 2. Two-layer silky fuzzy SDF drop shadow (top-left light: subtle glow on all sides, deeper right/bottom).
    const ThemeColor cardBg{22, 22, 24, 255};
    const ThemeColor footerBg{17, 17, 19, 255};
    const ThemeColor cardBorder{50, 50, 54, 255};
    const ThemeColor dividerCol{38, 38, 42, 255};

    mb.softShadow(l.card, dip(3.0f, s), dip(6.0f, s), cardRad, dip(32.0f, s), {0, 0, 0, 145});
    mb.softShadow(l.card, dip(1.0f, s), dip(2.5f, s), cardRad, dip(11.0f, s), {0, 0, 0, 115});
    mb.rect(l.card, cardBg, cardRad);

    // 3. Iconic slanted "!" banner on the top-left of the dialog (red for Danger, green for Positive!).
    const ThemeColor bannerBg = danger ? ThemeColor{154, 34, 34, 255} : ThemeColor{28, 108, 46, 255};
    const ThemeColor bannerAccent = danger ? ThemeColor{238, 52, 52, 255} : ThemeColor{62, 196, 86, 255};
    const ThemeColor bannerShadow = danger ? ThemeColor{96, 16, 16, 180} : ThemeColor{14, 62, 24, 180};
    const ThemeColor cornerFold = danger ? ThemeColor{202, 58, 58, 255} : ThemeColor{46, 146, 68, 255};

    {
        const float bx0 = l.bannerArea.x0 + 1.0f;
        const float by0 = l.bannerArea.y0 + 1.0f;
        const float by1 = l.bannerArea.y1;
        const float topRight = l.bannerArea.x1 - dip(10.0f, s);
        const float botRight = l.bannerArea.x1 + dip(10.0f, s);

        // Rounded top-left base matching card corner radius, plus the diagonal right slant.
        mb.rect(bx0, by0, bx0 + cardRad * 2.2f, by0 + cardRad * 2.2f, bannerBg, cardRad - 1.0f);
        mb.rect(bx0, by0 + cardRad, topRight - dip(4.0f, s), by1, bannerBg);
        mb.solidQuad(
                bx0 + cardRad, by0,
                topRight, by0,
                botRight, by1,
                bx0 + cardRad, by1,
                bannerBg);

        // Subtle top-left corner highlight triangle like the reference red banner.
        mb.solidQuad(
                bx0 + dip(4.0f, s), by0 + dip(2.0f, s),
                bx0 + dip(18.0f, s), by0 + dip(2.0f, s),
                bx0 + dip(2.0f, s), by0 + dip(18.0f, s),
                bx0 + dip(2.0f, s), by0 + dip(6.0f, s),
                cornerFold);

        // Bold tilted "!" centered in the slanted banner.
        const float exCx = (bx0 + (topRight + botRight) * 0.5f) * 0.5f;
        const float exCy = (by0 + by1) * 0.5f;
        const float exH = std::min(l.bannerArea.height() * 0.72f, dip(82.0f, s));
        mb.drawTiltedExclamation(exCx, exCy, exH, bannerAccent, bannerShadow, s);
    }

    // 4. Footer band (rounded bottom corners + crisp horizontal divider above it).
    mb.rect(l.footer.x0, l.footer.y0, l.footer.x1, l.footer.y1, footerBg, cardRad);
    // Square off the top of the footer so it joins the body cleanly.
    mb.rect(l.footer.x0 + 1.0f, l.footer.y0, l.footer.x1 - 1.0f, l.footer.y0 + cardRad, footerBg);
    mb.rect(l.footer.x0 + 1.0f, l.footer.y0, l.footer.x1 - 1.0f, l.footer.y0 + 1.0f, dividerCol);

    // 5. Title & wrapped message in the right content area.
    const float titleH = font.lineHeight(UiFontSize::Medium);
    mb.text(font, state.config.title, UiFontSize::Medium,
            l.contentArea.x0, l.contentArea.y0, titleH, false,
            {246, 246, 248, 255}, &l.contentArea);

    float msgH = 0.0f;
    if (!state.config.message.empty()) {
        msgH = mb.paragraph(font, state.config.message, UiFontSize::Regular,
                l.contentArea.x0, l.contentArea.y0 + titleH + dip(8.0f, s),
                l.contentArea.width(), {184, 188, 194, 255}, &l.contentArea);
    }
    (void)msgH;

    // 6. Optional single-line text input box (with selection highlight & blinking caret).
    if (state.config.hasInput && l.inputBox.valid()) {
        const float inputRad = dip(6.0f, s);
        const ThemeColor inputBg{14, 14, 16, 255};
        const ThemeColor inputBorder = danger ? ThemeColor{196, 62, 62, 255} : ThemeColor{54, 162, 74, 255};
        mb.rect(l.inputBox, inputBg, inputRad);
        mb.rect(l.inputBox, inputBorder, inputRad, std::max(1.0f, dip(1.2f, s)));

        const float padX = dip(10.0f, s);
        const UiRect textClip{l.inputBox.x0 + padX, l.inputBox.y0 + 2.0f, l.inputBox.x1 - padX, l.inputBox.y1 - 2.0f};
        const float caretX = font.measureWidth(state.inputText.substr(0, state.caretPos), UiFontSize::Regular);
        float scrollX = 0.0f;
        if (caretX > textClip.width() - dip(4.0f, s)) {
            scrollX = caretX - (textClip.width() - dip(4.0f, s));
        }

        if (state.hasSelection()) {
            const float sx0 = textClip.x0 + font.measureWidth(state.inputText.substr(0, state.selStart()), UiFontSize::Regular) - scrollX;
            const float sx1 = textClip.x0 + font.measureWidth(state.inputText.substr(0, state.selEnd()), UiFontSize::Regular) - scrollX;
            const float cx0 = std::clamp(sx0, textClip.x0, textClip.x1);
            const float cx1 = std::clamp(sx1, textClip.x0, textClip.x1);
            if (cx1 > cx0) {
                const ThemeColor selBg = danger
                        ? ThemeColor{196, 48, 48, 125}
                        : ThemeColor{42, 132, 62, 145};
                mb.rect(cx0, l.inputBox.y0 + dip(5.0f, s), cx1, l.inputBox.y1 - dip(5.0f, s), selBg, dip(2.0f, s));
            }
        }

        mb.text(font, state.inputText, UiFontSize::Regular,
                textClip.x0 - scrollX, l.inputBox.y0, l.inputBox.height(), true,
                {246, 246, 248, 255}, &textClip);

        // Blinking vertical caret (530ms half-period).
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - state.caretBlinkEpoch).count();
        if (((elapsedMs / 530) % 2) == 0) {
            const float cx = std::clamp(textClip.x0 + caretX - scrollX, textClip.x0, textClip.x1 - 1.0f);
            const float cw = std::max(1.0f, dip(1.3f, s));
            mb.rect(cx, l.inputBox.y0 + dip(6.0f, s), cx + cw, l.inputBox.y1 - dip(6.0f, s), {246, 246, 248, 255});
        }

        if (!state.errorText.empty()) {
            mb.text(font, state.errorText, UiFontSize::Small,
                    l.inputBox.x0, l.inputBox.y1 + dip(5.0f, s), font.lineHeight(UiFontSize::Small), false,
                    {248, 92, 92, 255}, &l.card);
        }
    }

    // 7. Footer Buttons (Cancel + Confirm).
    {
        const bool hov = (state.hovered == ModalHitId::CancelButton);
        const bool prs = (state.pressed == ModalHitId::CancelButton && hov);
        const ThemeColor bg = prs ? ThemeColor{28, 28, 31, 255}
                : (hov ? ThemeColor{42, 42, 46, 255} : ThemeColor{31, 31, 34, 255});
        const ThemeColor bd{56, 56, 62, 255};
        mb.rect(l.cancelBtn, bg, btnRad);
        mb.rect(l.cancelBtn, bd, btnRad, 1.0f);
        const float tw = font.measureWidth(state.config.cancelLabel, UiFontSize::Regular);
        mb.text(font, state.config.cancelLabel, UiFontSize::Regular,
                l.cancelBtn.x0 + (l.cancelBtn.width() - tw) * 0.5f,
                l.cancelBtn.y0, l.cancelBtn.height(), true, {242, 242, 245, 255}, &l.cancelBtn);
    }
    {
        const bool hov = (state.hovered == ModalHitId::ConfirmButton);
        const bool prs = (state.pressed == ModalHitId::ConfirmButton && hov);
        ThemeColor bg, bd, fg;
        if (danger) {
            // Matches Image 1's "Remove Member" button: rich dark crimson pill + bright red text.
            bg = prs ? ThemeColor{54, 18, 20, 255}
                    : (hov ? ThemeColor{82, 26, 30, 255} : ThemeColor{64, 22, 25, 255});
            bd = {104, 38, 42, 255};
            fg = {255, 74, 74, 255};
        } else {
            // Matches Image 3's "Continue" button: crisp green fill + white text.
            bg = prs ? ThemeColor{32, 98, 38, 255}
                    : (hov ? ThemeColor{52, 146, 58, 255} : ThemeColor{42, 126, 48, 255});
            bd = {66, 166, 72, 255};
            fg = {255, 255, 255, 255};
        }
        mb.rect(l.confirmBtn, bg, btnRad);
        mb.rect(l.confirmBtn, bd, btnRad, 1.0f);
        const float tw = font.measureWidth(state.config.confirmLabel, UiFontSize::Regular);
        mb.text(font, state.config.confirmLabel, UiFontSize::Regular,
                l.confirmBtn.x0 + (l.confirmBtn.width() - tw) * 0.5f,
                l.confirmBtn.y0, l.confirmBtn.height(), true, fg, &l.confirmBtn);
    }

    // 8. Crisp 1px outer rounded border around the entire dialog card (clips slanted banner edges cleanly!).
    mb.rect(l.card, cardBorder, cardRad, std::max(1.0f, dip(1.0f, s)));
    (void)theme;
}
