#include "ui/ui_status_bar.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

void StatusBarLayout::computeExplicit(const LayoutContext& ctx) {
    statusBar_.minusBtn = {};
    statusBar_.plusBtn = {};
    if (!ctx.bounds.valid() || !statusBar_.showZoomButtons) return;

    const float s = ctx.dpiScale;
    const float sbBtnW = dip(22.0f, s);
    const float sbBtnH = dip(18.0f, s);
    const float sbCy = (ctx.bounds.y0 + ctx.bounds.y1) * 0.5f;
    statusBar_.plusBtn = {
        ctx.bounds.x1 - dip(10.0f, s) - sbBtnW, sbCy - sbBtnH * 0.5f,
        ctx.bounds.x1 - dip(10.0f, s), sbCy + sbBtnH * 0.5f
    };
    statusBar_.minusBtn = {
        statusBar_.plusBtn.x0 - dip(4.0f, s) - sbBtnW, sbCy - sbBtnH * 0.5f,
        statusBar_.plusBtn.x0 - dip(4.0f, s), sbCy + sbBtnH * 0.5f
    };
}

UiStatusBar::UiStatusBar() {
    setSizeHint({0.0f, 26.0f});
    setLayoutManager(std::make_unique<StatusBarLayout>(*this));
}

UiStatusBarPart UiStatusBar::hitTestPart(const float px, const float py) const {
    if (!visible() || !bounds().valid()) return UiStatusBarPart::None;
    if (minusBtn.valid() && minusBtn.contains(px, py)) return UiStatusBarPart::Minus;
    if (plusBtn.valid() && plusBtn.contains(px, py)) return UiStatusBarPart::Plus;
    return UiStatusBarPart::None;
}

platform::CursorShape UiStatusBar::cursorShape() const {
    return (minusHovered || plusHovered) ? platform::CursorShape::Hand : platform::CursorShape::Arrow;
}

bool UiStatusBar::onMouseMove(const float x, const float y) {
    const UiStatusBarPart part = hitTestPart(x, y);
    const bool nextMinus = (part == UiStatusBarPart::Minus);
    const bool nextPlus = (part == UiStatusBarPart::Plus);
    if (nextMinus != minusHovered || nextPlus != plusHovered) {
        minusHovered = nextMinus;
        plusHovered = nextPlus;
        markDirty();
    }
    return part != UiStatusBarPart::None;
}

bool UiStatusBar::onMouseDown(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft) return false;
    const UiStatusBarPart part = hitTestPart(x, y);
    if (part == UiStatusBarPart::None) return false;
    pressedPart_ = part;
    markDirty();
    return true;
}

bool UiStatusBar::onMouseUp(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft || pressedPart_ == UiStatusBarPart::None) return false;
    const UiStatusBarPart pressed = pressedPart_;
    pressedPart_ = UiStatusBarPart::None;
    markDirty();
    if (hitTestPart(x, y) == pressed) {
        if (pressed == UiStatusBarPart::Minus && onZoomOut) onZoomOut();
        else if (pressed == UiStatusBarPart::Plus && onZoomIn) onZoomIn();
    }
    return true;
}

void UiStatusBar::onMouseLeave() {
    if (minusHovered || plusHovered || pressedPart_ != UiStatusBarPart::None) {
        minusHovered = false;
        plusHovered = false;
        pressedPart_ = UiStatusBarPart::None;
        markDirty();
    }
}

void UiStatusBar::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    const UiRect& statusBar = bounds();
    if (!statusBar.valid()) return;
    mb.rect(statusBar, ctx.theme.statusBarBg);
    const float s = ctx.dpiScale;
    const float stroke1 = std::max(1.0f, std::round(1.1f * s));
    const float statusTextTop = statusBar.y0;
    const float rw = rightText.empty()
            ? 0.0f
            : ctx.font.measureText(rightText, UiFontSize::Regular).width;
    const float statusLeftX = statusBar.x0 + dip(12.0f, s);
    const float rightAnchorX = minusBtn.valid()
            ? (minusBtn.x0 - dip(10.0f, s))
            : (statusBar.x1 - dip(12.0f, s));
    const float statusLeftRightLimit = rightAnchorX - dip(8.0f, s) - rw;
    const std::string leftStatus = ctx.font.truncateToWidth(
            leftText, UiFontSize::Regular, std::max(0.0f, statusLeftRightLimit - statusLeftX));
    mb.text(ctx.font, leftStatus, UiFontSize::Regular,
            statusLeftX, statusTextTop, statusBar.height(), true,
            ctx.theme.textPrimary, &statusBar);

    if (minusBtn.valid()) {
        if (minusHovered) {
            mb.rect(minusBtn, ctx.theme.itemHover, dip(3.0f, s));
        }
        mb.rect(minusBtn.x0 + dip(6.0f, s), (minusBtn.y0 + minusBtn.y1) * 0.5f,
                minusBtn.x1 - dip(6.0f, s), (minusBtn.y0 + minusBtn.y1) * 0.5f + stroke1,
                ctx.theme.iconDefault);
    }
    if (plusBtn.valid()) {
        if (plusHovered) {
            mb.rect(plusBtn, ctx.theme.itemHover, dip(3.0f, s));
        }
        mb.drawPlus((plusBtn.x0 + plusBtn.x1) * 0.5f,
                (plusBtn.y0 + plusBtn.y1) * 0.5f,
                dip(4.0f, s), stroke1, ctx.theme.iconDefault);
    }

    if (!rightText.empty()) {
        mb.text(ctx.font, rightText, UiFontSize::Regular,
                rightAnchorX - rw, statusTextTop, statusBar.height(),
                true, ctx.theme.textPrimary, &statusBar);
    }
}
