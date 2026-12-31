#include "ui/modal_dialog.hpp"
#include "ui/ui_icons.hpp"

#include <algorithm>
#include <cmath>

namespace {

// Draws a tilted tapered exclamation mark "!" centered at (cx, cy) inside the slanted banner.
void drawTiltedExclamation(
        UiMeshBuilder& mb,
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
        mb.solidQuad(x0, y0, x1, y1, x2, y2, x3, y3, c);

        // Round dot beneath the wedge bar.
        float dcx, dcy;
        rot(0.0f, h * 0.34f, ox, oy, dcx, dcy);
        const float dr = h * 0.125f;
        mb.rect(dcx - dr, dcy - dr, dcx + dr, dcy + dr, c, dr);
    };

    drawAt(dip(2.0f, s), dip(2.5f, s), shadowCol);
    drawAt(0.0f, 0.0f, mainCol);
}

}  // namespace

void ModalDialogState::init(ModalDialogConfig cfg) {
    config = std::move(cfg);
    input.text = config.initialInput;
    errorText.clear();
    progressFraction = 0.0f;
    progressCanceling = false;
    hovered = ModalHitId::None;
    pressed = ModalHitId::None;
    if (config.isProgress) {
        focusedButton = ModalHitId::CancelButton;
    } else if (config.defaultButton == ModalDefaultButton::Cancel && !config.cancelLabel.empty()) {
        focusedButton = ModalHitId::CancelButton;
    } else {
        focusedButton = ModalHitId::ConfirmButton;
    }
    draggingSelection = false;
    finished = false;
    accepted = false;

    if (config.hasInput) {
        input.selAnchorByte = 0;
        input.caretByte = input.text.size();
        if (config.selectStemOnly) {
            const size_t dot = input.text.rfind('.');
            if (dot != std::string::npos && dot > 0) {
                input.caretByte = dot;
            }
        }
    } else {
        input.selAnchorByte = 0;
        input.caretByte = 0;
    }
    resetBlink();
}

void ModalDialogState::resetBlink() {
    caretBlinkEpoch = std::chrono::steady_clock::now();
}

void ModalDialogState::selectAll() {
    input.selectAll();
    resetBlink();
}

void ModalDialogState::clearSelectionTo(const size_t pos) {
    input.clearSelectionTo(pos);
    resetBlink();
}

void ModalDialogState::deleteSelection() {
    if (input.deleteSelection()) {
        errorText.clear();
        resetBlink();
    }
}

void ModalDialogState::insertUtf8(const std::string& utf8) {
    if (input.insertUtf8(utf8)) {
        errorText.clear();
        resetBlink();
    }
}

void ModalDialogState::backspace() {
    if (input.backspace()) {
        errorText.clear();
        resetBlink();
    }
}

void ModalDialogState::deleteForward() {
    if (input.deleteForward()) {
        errorText.clear();
        resetBlink();
    }
}

void ModalDialogState::moveLeft(const bool shift) {
    input.moveCaretLeft(shift);
    resetBlink();
}

void ModalDialogState::moveRight(const bool shift) {
    input.moveCaretRight(shift);
    resetBlink();
}

void ModalDialogState::moveHome(const bool shift) {
    input.moveCaretHome(shift);
    resetBlink();
}

void ModalDialogState::moveEnd(const bool shift) {
    input.moveCaretEnd(shift);
    resetBlink();
}

size_t ModalDialogState::byteIndexForInputX(
        const ModalDialogLayout& layout, UiFontAtlas& font, const float clientX) const {
    const float s = layout.dpiScale;
    const float padX = dip(10.0f, s);
    const float clipW = layout.inputBox.valid() ? std::max(0.0f, layout.inputBox.width() - padX * 2.0f) : 0.0f;
    return input.byteIndexForX(font, UiFontSize::Regular,
            layout.inputBox.x0 + padX, clipW, dip(4.0f, s), clientX);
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

    // Estimate wrapped message height accurately via UiFontAtlas::measureParagraph.
    // Progress modals keep a stable single-line status height so the card never jumps as filenames change.
    float msgH = 0.0f;
    if (state.config.isProgress) {
        msgH = font.textHeight(UiFontSize::Regular);
    } else if (!state.config.message.empty()) {
        msgH = font.measureParagraph(state.config.message, UiFontSize::Regular, contentW).height;
    }

    const float titleH = font.textHeight(UiFontSize::Medium);
    const float inputH = state.config.hasInput ? dip(34.0f, s) : 0.0f;
    const float inputGap = state.config.hasInput ? dip(12.0f, s) : 0.0f;
    const float progressH = state.config.isProgress ? dip(10.0f, s) : 0.0f;
    const float progressGap = state.config.isProgress ? dip(14.0f, s) : 0.0f;
    const float errH = (!state.errorText.empty()) ? (font.textHeight(UiFontSize::Small) + dip(6.0f, s)) : 0.0f;
    const float msgGap = msgH > 0.0f ? dip(10.0f, s) : 0.0f;
    const float checkH = state.hasCheckbox() ? dip(28.0f, s) : 0.0f;
    const float checkGap = state.hasCheckbox() ? dip(12.0f, s) : 0.0f;

    const float topBodyH = std::max(
            dip(116.0f, s),
            contentPadTop + titleH + msgGap + msgH + inputGap + inputH + progressGap + progressH + errH + checkGap + checkH + contentPadBot);
    const float footerH = dip(58.0f, s);
    const float maxCardH = std::max(
            std::min(static_cast<float>(fbHeight), dip(160.0f, s)),
            static_cast<float>(fbHeight) - dip(40.0f, s));
    const float cardH = std::min(topBodyH + footerH, maxCardH);

    const float cardX0 = std::round((static_cast<float>(fbWidth) - cardW) * 0.5f);
    const float cardY0 = std::round((static_cast<float>(fbHeight) - cardH) * 0.5f);
    l.card = {cardX0, cardY0, cardX0 + cardW, cardY0 + cardH};
    l.footer = {l.card.x0, l.card.y1 - footerH, l.card.x1, l.card.y1};
    l.bannerArea = {l.card.x0, l.card.y0, l.card.x0 + bannerW, l.footer.y0};
    l.contentArea = {l.bannerArea.x1 + contentPadX, l.card.y0 + contentPadTop,
                     l.card.x1 - contentPadX, std::max(l.card.y0 + contentPadTop, l.footer.y0 - contentPadBot)};

    if (state.config.isProgress) {
        const float py0 = std::round(l.contentArea.y0 + titleH + msgGap + msgH + progressGap);
        l.progressTrack = {l.contentArea.x0, py0, l.contentArea.x1, py0 + progressH};
    }

    if (state.config.hasInput) {
        const float availContentH = std::max(0.0f, l.contentArea.height());
        const float maxMsgH = std::max(0.0f, availContentH - titleH - msgGap - inputGap - inputH - errH);
        const float clampedMsgH = std::min(msgH, maxMsgH);
        const float desiredIy0 = l.contentArea.y0 + titleH + (clampedMsgH > 0.0f ? (msgGap + clampedMsgH) : 0.0f) + inputGap;
        const float maxIy0 = std::max(l.contentArea.y0, l.footer.y0 - dip(8.0f, s) - inputH - errH);
        const float iy0 = std::min(desiredIy0, maxIy0);
        const float iy1 = std::min(iy0 + inputH, l.footer.y0 - dip(4.0f, s));
        l.inputBox = {l.contentArea.x0, iy0, l.contentArea.x1, iy1};
    }

    // The checkbox sits at the bottom of the content, so it stays visible when a long message has to be cut off.
    if (state.hasCheckbox()) {
        l.checkboxRow = {l.contentArea.x0, l.contentArea.y1 - checkH, l.contentArea.x1, l.contentArea.y1};
    }

    // Buttons right-aligned in the footer band (Cancel on left, Confirm on right; progress modal shows only Cancel).
    const float btnH = dip(34.0f, s);
    const float btnGap = dip(10.0f, s);
    const float btnPadRight = dip(18.0f, s);
    const float btnCy = (l.footer.y0 + l.footer.y1) * 0.5f;
    if (state.config.isProgress) {
        const std::string cancelText = state.progressCanceling
                ? "Canceling..."
                : (state.config.cancelLabel.empty() ? std::string("Cancel") : state.config.cancelLabel);
        const float cancelW = std::max(dip(96.0f, s),
                font.measureText(cancelText, UiFontSize::Regular).width + dip(36.0f, s));
        l.confirmBtn = {};
        l.cancelBtn = {
            l.footer.x1 - btnPadRight - cancelW, btnCy - btnH * 0.5f,
            l.footer.x1 - btnPadRight, btnCy + btnH * 0.5f
        };
    } else {
        const float confirmW = std::max(dip(96.0f, s),
                font.measureText(state.config.confirmLabel, UiFontSize::Regular).width + dip(36.0f, s));
        const float cancelW = std::max(dip(84.0f, s),
                font.measureText(state.config.cancelLabel, UiFontSize::Regular).width + dip(32.0f, s));

        l.confirmBtn = {
            l.footer.x1 - btnPadRight - confirmW, btnCy - btnH * 0.5f,
            l.footer.x1 - btnPadRight, btnCy + btnH * 0.5f
        };
        if (!state.config.cancelLabel.empty()) {
            l.cancelBtn = {
                l.confirmBtn.x0 - btnGap - cancelW, btnCy - btnH * 0.5f,
                l.confirmBtn.x0 - btnGap, btnCy + btnH * 0.5f
            };
        } else {
            l.cancelBtn = {};
        }
    }

    return l;
}

ModalHitId hitTestModalDialog(
        const ModalDialogLayout& l,
        const ModalDialogState& state,
        const float px, const float py) {
    if (l.confirmBtn.valid() && l.confirmBtn.contains(px, py)) return ModalHitId::ConfirmButton;
    if (l.cancelBtn.valid() && l.cancelBtn.contains(px, py)) return ModalHitId::CancelButton;
    if (state.config.hasInput && l.inputBox.contains(px, py)) return ModalHitId::InputBox;
    if (state.hasCheckbox() && l.checkboxRow.contains(px, py)) return ModalHitId::Checkbox;
    if (l.card.contains(px, py)) return ModalHitId::Card;
    return ModalHitId::Scrim;
}

void appendModalDialogMesh(
        const ModalDialogLayout& l,
        const Theme& theme,
        const ModalDialogState& state,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices) {
    if (l.fbWidth <= 0 || l.fbHeight <= 0 || !l.card.valid()) return;
    UiMeshBuilder mb(l.fbWidth, l.fbHeight, outVertices, outIndices);
    const float s = l.dpiScale;
    const float cardRad = dip(10.0f, s);
    const float btnRad = dip(7.0f, s);
    const ModalTonePalette pal = modalTonePalette(state.config.tone);
    const bool dark = theme.darkMode;

    // 1. Translucent scrim over the entire window.
    mb.rect(0.0f, 0.0f, static_cast<float>(l.fbWidth), static_cast<float>(l.fbHeight),
            dark ? ThemeColor{0, 0, 0, 150} : ThemeColor{0, 0, 0, 88});

    // 2. Two-layer silky fuzzy SDF drop shadow + theme-aware card/footer surfaces.
    const ThemeColor cardBg = dark ? ThemeColor{22, 22, 24, 255} : ThemeColor{252, 252, 253, 255};
    const ThemeColor footerBg = dark ? ThemeColor{17, 17, 19, 255} : ThemeColor{243, 243, 245, 255};
    const ThemeColor cardBorder = dark ? ThemeColor{50, 50, 54, 255} : ThemeColor{206, 208, 214, 255};
    const ThemeColor dividerCol = dark ? ThemeColor{38, 38, 42, 255} : ThemeColor{226, 228, 232, 255};
    const ThemeColor titleCol = dark ? ThemeColor{246, 246, 248, 255} : theme.textPrimary;
    const ThemeColor msgCol = dark ? ThemeColor{184, 188, 194, 255} : theme.textSecondary;

    mb.softShadow(l.card, dip(3.0f, s), dip(6.0f, s), cardRad, dip(32.0f, s),
            dark ? ThemeColor{0, 0, 0, 145} : ThemeColor{0, 0, 0, 62});
    mb.softShadow(l.card, dip(1.0f, s), dip(2.5f, s), cardRad, dip(11.0f, s),
            dark ? ThemeColor{0, 0, 0, 115} : ThemeColor{0, 0, 0, 44});
    mb.rect(l.card, cardBg, cardRad);

    // 3. Iconic slanted "!" banner on the top-left of the dialog (supports all 5 tones).
    {
        const float bx0 = l.bannerArea.x0 + 1.0f;
        const float by0 = l.bannerArea.y0 + 1.0f;
        const float by1 = l.bannerArea.y1;
        const float topRight = l.bannerArea.x1 - dip(10.0f, s);
        const float botRight = l.bannerArea.x1 + dip(10.0f, s);

        // Rounded top-left base matching card corner radius, plus the diagonal right slant.
        mb.rect(bx0, by0, bx0 + cardRad * 2.2f, by0 + cardRad * 2.2f, pal.bannerBg, cardRad - 1.0f);
        mb.rect(bx0, by0 + cardRad, topRight - dip(4.0f, s), by1, pal.bannerBg);
        mb.solidQuad(
                bx0 + cardRad, by0,
                topRight, by0,
                botRight, by1,
                bx0 + cardRad, by1,
                pal.bannerBg);

        // Subtle top-left corner highlight triangle.
        mb.solidQuad(
                bx0 + dip(4.0f, s), by0 + dip(2.0f, s),
                bx0 + dip(18.0f, s), by0 + dip(2.0f, s),
                bx0 + dip(2.0f, s), by0 + dip(18.0f, s),
                bx0 + dip(2.0f, s), by0 + dip(6.0f, s),
                pal.cornerFold);

        // Bold tilted "!" centered in the slanted banner.
        const float exCx = (bx0 + (topRight + botRight) * 0.5f) * 0.5f;
        const float exCy = (by0 + by1) * 0.5f;
        const float exH = std::min(l.bannerArea.height() * 0.72f, dip(82.0f, s));
        drawTiltedExclamation(mb, exCx, exCy, exH, pal.accent, pal.bannerShadow, s);
    }

    // 4. Footer band (rounded bottom corners + crisp horizontal divider above it).
    mb.rect(l.footer.x0, l.footer.y0, l.footer.x1, l.footer.y1, footerBg, cardRad);
    // Square off the top of the footer so it joins the body cleanly.
    mb.rect(l.footer.x0 + 1.0f, l.footer.y0, l.footer.x1 - 1.0f, l.footer.y0 + cardRad, footerBg);
    mb.rect(l.footer.x0 + 1.0f, l.footer.y0, l.footer.x1 - 1.0f, l.footer.y0 + 1.0f, dividerCol);

    // 5. Title & message / progress status in the right content area.
    const float titleH = font.textHeight(UiFontSize::Medium);
    mb.text(font, state.config.title, UiFontSize::Medium,
            l.contentArea.x0, l.contentArea.y0, titleH, false,
            titleCol, &l.contentArea);

    if (state.config.isProgress) {
        const float pct = std::clamp(state.progressFraction, 0.0f, 1.0f);
        const int pctInt = static_cast<int>(std::lround(pct * 100.0f));
        const std::string pctStr = std::to_string(pctInt) + "%";
        const float pctW = font.measureText(pctStr, UiFontSize::Regular).width;
        const float msgTop = l.contentArea.y0 + titleH + dip(10.0f, s);
        const float msgH = font.textHeight(UiFontSize::Regular);
        const float statusMaxW = std::max(0.0f, l.contentArea.width() - pctW - dip(12.0f, s));
        const std::string statusLine = font.truncateToWidth(
                state.progressCanceling ? std::string("Canceling...") : state.config.message,
                UiFontSize::Regular, statusMaxW);
        if (!statusLine.empty()) {
            mb.text(font, statusLine, UiFontSize::Regular,
                    l.contentArea.x0, msgTop, msgH, false, msgCol, &l.contentArea);
        }
        mb.text(font, pctStr, UiFontSize::Regular,
                l.contentArea.x1 - pctW, msgTop, msgH, false, titleCol, &l.contentArea);

        if (l.progressTrack.valid()) {
            const float trackRad = l.progressTrack.height() * 0.5f;
            const ThemeColor trackBg = dark ? ThemeColor{14, 14, 16, 255} : ThemeColor{228, 230, 236, 255};
            const ThemeColor trackBd = dark ? ThemeColor{48, 48, 54, 255} : ThemeColor{202, 204, 212, 255};
            mb.rect(l.progressTrack, trackBg, trackRad);
            const float fillW = std::round(l.progressTrack.width() * pct);
            if (fillW >= 2.0f) {
                const UiRect fillRect{
                    l.progressTrack.x0,
                    l.progressTrack.y0,
                    std::min(l.progressTrack.x1, l.progressTrack.x0 + std::max(fillW, l.progressTrack.height())),
                    l.progressTrack.y1
                };
                mb.rectClipped(fillRect, pal.accent, l.progressTrack, trackRad);
            }
            mb.rect(l.progressTrack, trackBd, trackRad, 1.0f);
        }
    } else if (!state.config.message.empty()) {
        const float msgTop = l.contentArea.y0 + titleH + dip(10.0f, s);
        float msgBottom = l.contentArea.y1;
        if (state.config.hasInput && l.inputBox.valid()) msgBottom = std::min(msgBottom, l.inputBox.y0 - dip(6.0f, s));
        if (state.hasCheckbox()) msgBottom = std::min(msgBottom, l.checkboxRow.y0 - dip(6.0f, s));
        const UiRect msgClip{l.contentArea.x0, msgTop, l.contentArea.x1, msgBottom};
        if (msgClip.valid()) {
            mb.paragraph(font, state.config.message, UiFontSize::Regular,
                    l.contentArea.x0, msgTop,
                    l.contentArea.width(), msgCol, &msgClip);
        }
    }

    // 6. Optional single-line text input box (with selection highlight & blinking caret).
    if (state.config.hasInput && l.inputBox.valid()) {
        const float inputRad = dip(6.0f, s);
        const ThemeColor inputBg = dark ? ThemeColor{14, 14, 16, 255} : ThemeColor{255, 255, 255, 255};
        const ThemeColor inputBorder = pal.inputBorder;
        const ThemeColor inputTextCol = dark ? ThemeColor{246, 246, 248, 255} : ThemeColor{24, 24, 24, 255};
        const ThemeColor selBg = dark ? pal.selectionBg : withAlphaScale(pal.selectionBg, 0.55f);
        const ThemeColor errCol = dark ? ThemeColor{248, 92, 92, 255} : ThemeColor{196, 43, 28, 255};
        mb.rect(l.inputBox, inputBg, inputRad);
        mb.rect(l.inputBox, inputBorder, inputRad, std::max(1.0f, dip(1.2f, s)));

        const float padX = dip(10.0f, s);
        const UiRect textClip{l.inputBox.x0 + padX, l.inputBox.y0 + 2.0f, l.inputBox.x1 - padX, l.inputBox.y1 - 2.0f};
        const size_t clampedCaret = std::min(state.input.caretByte, state.input.text.size());
        const float caretX = font.measureWidth(state.input.text.substr(0, clampedCaret), UiFontSize::Regular);
        const float scrollX = state.input.computeScrollX(
                font, UiFontSize::Regular,
                std::max(0.0f, l.inputBox.width() - padX * 2.0f), dip(4.0f, s));

        if (state.hasSelection()) {
            const float sx0 = textClip.x0 + font.measureWidth(state.input.text.substr(0, state.selStart()), UiFontSize::Regular) - scrollX;
            const float sx1 = textClip.x0 + font.measureWidth(state.input.text.substr(0, state.selEnd()), UiFontSize::Regular) - scrollX;
            const float cx0 = std::clamp(sx0, textClip.x0, textClip.x1);
            const float cx1 = std::clamp(sx1, textClip.x0, textClip.x1);
            if (cx1 > cx0) {
                mb.rect(cx0, l.inputBox.y0 + dip(5.0f, s), cx1, l.inputBox.y1 - dip(5.0f, s), selBg, dip(2.0f, s));
            }
        }

        mb.text(font, state.input.text, UiFontSize::Regular,
                textClip.x0 - scrollX, l.inputBox.y0, l.inputBox.height(), true,
                inputTextCol, &textClip);

        // Blinking vertical caret (530ms half-period).
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - state.caretBlinkEpoch).count();
        if (((elapsedMs / 530) % 2) == 0) {
            const float cx = std::clamp(textClip.x0 + caretX - scrollX, textClip.x0, textClip.x1 - 1.0f);
            const float cw = std::max(1.0f, dip(1.3f, s));
            mb.rect(cx, l.inputBox.y0 + dip(6.0f, s), cx + cw, l.inputBox.y1 - dip(6.0f, s), inputTextCol);
        }

        if (!state.errorText.empty()) {
            const UiRect errClip{l.contentArea.x0, l.inputBox.y1, l.contentArea.x1, l.footer.y0 - dip(2.0f, s)};
            if (errClip.valid()) {
                mb.text(font, state.errorText, UiFontSize::Small,
                        l.inputBox.x0, l.inputBox.y1 + dip(5.0f, s), font.textHeight(UiFontSize::Small), false,
                        errCol, &errClip);
            }
        }
    }

    // 7. Optional checkbox with its label. The whole row is clickable.
    if (state.hasCheckbox() && l.checkboxRow.valid()) {
        const bool checked = state.config.checkboxChecked;
        const bool hov = (state.hovered == ModalHitId::Checkbox);
        const float side = dip(18.0f, s);
        const float cy = (l.checkboxRow.y0 + l.checkboxRow.y1) * 0.5f;
        const UiRect box{l.checkboxRow.x0, std::round(cy - side * 0.5f), l.checkboxRow.x0 + side, std::round(cy + side * 0.5f)};
        const ThemeColor offBg = dark ? ThemeColor{14, 14, 16, 255} : ThemeColor{255, 255, 255, 255};
        const ThemeColor offBorder = dark ? ThemeColor{132, 134, 142, 255} : ThemeColor{120, 122, 130, 255};
        mb.rect(box, checked ? pal.accent : offBg, dip(4.0f, s));
        mb.rect(box, (checked || hov) ? pal.accent : offBorder, dip(4.0f, s), std::max(1.0f, dip(1.2f, s)));
        if (checked) {
            drawUiIcon(mb, font, UiIcon::Check, dip(12.0f, s),
                    (box.x0 + box.x1) * 0.5f, cy, ThemeColor{255, 255, 255, 255}, s);
        }
        mb.text(font, state.config.checkboxLabel, UiFontSize::Regular,
                box.x1 + dip(9.0f, s), l.checkboxRow.y0, l.checkboxRow.height(), true, titleCol, &l.checkboxRow);
    }

    // 8. Footer Buttons (optional Cancel + optional Confirm).
    const bool showCancelFocus = !state.config.isProgress && l.cancelBtn.valid() &&
            !state.config.hasInput && state.focusedButton == ModalHitId::CancelButton;
    const bool confirmFocused = !state.config.isProgress && l.confirmBtn.valid() &&
            (state.config.hasInput || state.focusedButton == ModalHitId::ConfirmButton);
    const bool showConfirmFocus = confirmFocused &&
            (state.config.confirmStyle == ModalConfirmStyle::Neutral ||
             state.config.defaultButton == ModalDefaultButton::Cancel);
    const ThemeColor neutralFocusBorder = dark ? ThemeColor{210, 214, 224, 255} : ThemeColor{48, 52, 62, 255};
    if (l.cancelBtn.valid()) {
        const bool disabled = state.config.isProgress && state.progressCanceling;
        const bool hov = !disabled && (state.hovered == ModalHitId::CancelButton);
        const bool prs = !disabled && (state.pressed == ModalHitId::CancelButton && hov);
        const ThemeColor bg = dark
                ? (prs ? ThemeColor{28, 28, 31, 255}
                       : (hov ? ThemeColor{52, 52, 58, 255}
                              : (showCancelFocus ? ThemeColor{42, 42, 48, 255} : ThemeColor{31, 31, 34, 255})))
                : (prs ? ThemeColor{228, 230, 236, 255}
                       : (hov ? ThemeColor{242, 244, 248, 255}
                              : (showCancelFocus ? ThemeColor{240, 242, 248, 255} : ThemeColor{255, 255, 255, 255})));
        const ThemeColor bd = showCancelFocus
                ? neutralFocusBorder
                : (dark ? ThemeColor{56, 56, 62, 255} : ThemeColor{208, 210, 216, 255});
        const float bdStroke = showCancelFocus ? std::max(1.5f, dip(1.8f, s)) : 1.0f;
        const ThemeColor fg = disabled
                ? (dark ? ThemeColor{140, 142, 148, 255} : ThemeColor{132, 134, 140, 255})
                : (dark ? ThemeColor{244, 244, 247, 255} : ThemeColor{24, 24, 28, 255});
        const std::string cancelText = disabled
                ? std::string("Canceling...")
                : (state.config.cancelLabel.empty() ? std::string("Cancel") : state.config.cancelLabel);
        mb.rect(l.cancelBtn, bg, btnRad);
        mb.rect(l.cancelBtn, bd, btnRad, bdStroke);
        const float tw = font.measureText(cancelText, UiFontSize::Regular).width;
        mb.text(font, cancelText, UiFontSize::Regular,
                l.cancelBtn.x0 + (l.cancelBtn.width() - tw) * 0.5f,
                l.cancelBtn.y0, l.cancelBtn.height(), true, fg, &l.cancelBtn);
    }
    if (l.confirmBtn.valid()) {
        const bool hov = (state.hovered == ModalHitId::ConfirmButton);
        const bool prs = (state.pressed == ModalHitId::ConfirmButton && hov);
        const bool neutralConfirm = (state.config.confirmStyle == ModalConfirmStyle::Neutral);
        const bool lightDanger = (!neutralConfirm && !dark && state.config.tone == ModalTone::Danger);
        const ThemeColor bg = neutralConfirm
                ? (dark
                        ? (prs ? ThemeColor{26, 26, 29, 255}
                               : (hov ? ThemeColor{46, 46, 52, 255}
                                      : (showConfirmFocus ? ThemeColor{42, 42, 48, 255} : ThemeColor{31, 31, 34, 255})))
                        : (prs ? ThemeColor{230, 232, 238, 255}
                               : (hov ? ThemeColor{244, 245, 249, 255}
                                      : (showConfirmFocus ? ThemeColor{240, 242, 248, 255} : ThemeColor{255, 255, 255, 255}))))
                : (lightDanger
                        ? (prs ? ThemeColor{152, 28, 18, 255}
                               : (hov ? ThemeColor{178, 36, 22, 255} : ThemeColor{196, 43, 28, 255}))
                        : (prs ? pal.btnPressed : (hov ? pal.btnHover : pal.btnBg)));
        const ThemeColor bd = neutralConfirm
                ? (showConfirmFocus
                        ? neutralFocusBorder
                        : (dark ? ThemeColor{56, 56, 62, 255} : ThemeColor{208, 210, 216, 255}))
                : (showConfirmFocus
                        ? (lightDanger ? ThemeColor{255, 206, 206, 255} : pal.accent)
                        : (lightDanger ? ThemeColor{172, 34, 22, 255} : pal.btnBorder));
        const float bdStroke = showConfirmFocus ? std::max(1.5f, dip(1.8f, s)) : 1.0f;
        const ThemeColor fg = neutralConfirm
                ? (dark ? ThemeColor{242, 242, 245, 255} : ThemeColor{26, 26, 28, 255})
                : (lightDanger ? ThemeColor{255, 255, 255, 255} : pal.btnText);
        mb.rect(l.confirmBtn, bg, btnRad);
        mb.rect(l.confirmBtn, bd, btnRad, bdStroke);
        const float tw = font.measureText(state.config.confirmLabel, UiFontSize::Regular).width;
        mb.text(font, state.config.confirmLabel, UiFontSize::Regular,
                l.confirmBtn.x0 + (l.confirmBtn.width() - tw) * 0.5f,
                l.confirmBtn.y0, l.confirmBtn.height(), true, fg, &l.confirmBtn);
    }

    // 9. Crisp 1px outer rounded border around the entire dialog card (clips slanted banner edges cleanly!).
    mb.rect(l.card, cardBorder, cardRad, std::max(1.0f, dip(1.0f, s)));
}
