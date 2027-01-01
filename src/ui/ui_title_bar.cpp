#include "ui/ui_title_bar.hpp"

#include "ui/ui_icons.hpp"

#include <algorithm>
#include <memory>
#include <utility>

void TitleBarLayout::computeExplicit(const LayoutContext& ctx) {
    titleBar_.btnClose = {};
    titleBar_.btnMaximize = {};
    titleBar_.btnMinimize = {};
    if (!ctx.bounds.valid()) return;

    const float capBtnW = dip(44.0f, ctx.dpiScale);
    float rightX = ctx.bounds.x1;

    titleBar_.btnClose = {rightX - capBtnW, ctx.bounds.y0, rightX, ctx.bounds.y1};
    rightX = titleBar_.btnClose.x0;

    if (titleBar_.showMaximize) {
        titleBar_.btnMaximize = {rightX - capBtnW, ctx.bounds.y0, rightX, ctx.bounds.y1};
        rightX = titleBar_.btnMaximize.x0;
    }
    if (titleBar_.showMinimize) {
        titleBar_.btnMinimize = {rightX - capBtnW, ctx.bounds.y0, rightX, ctx.bounds.y1};
    }
}

UiTitleBar::UiTitleBar() {
    setSizeHint({0.0f, 38.0f});
    setLayoutManager(std::make_unique<TitleBarLayout>(*this));
}

UiTitleBarPart UiTitleBar::hitTestPart(const float px, const float py) const {
    if (!visible() || !bounds().valid() || !bounds().contains(px, py)) {
        return UiTitleBarPart::None;
    }
    if (btnClose.valid() && btnClose.contains(px, py)) return UiTitleBarPart::Close;
    if (btnMaximize.valid() && btnMaximize.contains(px, py)) return UiTitleBarPart::Maximize;
    if (btnMinimize.valid() && btnMinimize.contains(px, py)) return UiTitleBarPart::Minimize;
    return UiTitleBarPart::DragArea;
}

platform::CursorShape UiTitleBar::cursorShape() const {
    return (hoveredPart_ != UiTitleBarPart::None && hoveredPart_ != UiTitleBarPart::DragArea)
            ? platform::CursorShape::Hand
            : platform::CursorShape::Arrow;
}

bool UiTitleBar::onMouseMove(const float x, const float y) {
    const UiTitleBarPart next = hitTestPart(x, y);
    if (next != hoveredPart_) {
        hoveredPart_ = next;
        markDirty();
    }
    return next != UiTitleBarPart::None;
}

bool UiTitleBar::onMouseDown(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft) return false;
    const UiTitleBarPart part = hitTestPart(x, y);
    if (part == UiTitleBarPart::None || part == UiTitleBarPart::DragArea) return false;
    pressedPart_ = part;
    markDirty();
    return true;
}

bool UiTitleBar::onMouseUp(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft || pressedPart_ == UiTitleBarPart::None) return false;
    const UiTitleBarPart armed = std::exchange(pressedPart_, UiTitleBarPart::None);
    markDirty();
    if (hitTestPart(x, y) == armed) {
        if (armed == UiTitleBarPart::Close && onCloseClicked) onCloseClicked();
        else if (armed == UiTitleBarPart::Maximize && onMaximizeClicked) onMaximizeClicked();
        else if (armed == UiTitleBarPart::Minimize && onMinimizeClicked) onMinimizeClicked();
    }
    return true;
}

void UiTitleBar::onMouseLeave() {
    if (hoveredPart_ != UiTitleBarPart::None || pressedPart_ != UiTitleBarPart::None) {
        hoveredPart_ = UiTitleBarPart::None;
        pressedPart_ = UiTitleBarPart::None;
        markDirty();
    }
}

void UiTitleBar::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    const UiRect& r = bounds();
    if (!r.valid()) return;

    const float dpi = ctx.dpiScale;
    const ThemeColor barBg = windowFocused ? ctx.theme.titleBarBg : ctx.theme.titleBarInactiveBg;
    mb.rect(r, barBg);
    if (drawBottomSeparator) {
        mb.rect(r.x0, r.y1 - 1.0f, r.x1, r.y1, ctx.theme.separator);
    }

    float leftButtonX = btnClose.valid() ? btnClose.x0 : r.x1;
    if (btnMaximize.valid()) leftButtonX = std::min(leftButtonX, btnMaximize.x0);
    if (btnMinimize.valid()) leftButtonX = std::min(leftButtonX, btnMinimize.x0);

    float titleX = r.x0 + dip(10.0f, dpi);
    const float iconSz = dip(16.0f, dpi);
    const float cy = (r.y0 + r.y1) * 0.5f;
    if (iconLayer >= 0 && titleX + iconSz <= leftButtonX - dip(8.0f, dpi)) {
        mb.iconQuad(titleX, cy - iconSz * 0.5f, titleX + iconSz, cy + iconSz * 0.5f, iconLayer);
        titleX += iconSz + dip(7.0f, dpi);
    }

    const float titleMaxW = std::max(0.0f, leftButtonX - titleX - dip(10.0f, dpi));
    if (titleMaxW > dip(4.0f, dpi) && !title.empty()) {
        const std::string titleClip = ctx.font.truncateToWidth(title, UiFontSize::Regular, titleMaxW);
        mb.text(ctx.font, titleClip, UiFontSize::Regular,
                titleX, r.y0, r.height(), /*vCenter=*/true,
                windowFocused ? ctx.theme.textPrimary : ctx.theme.textSecondary, &r);
    }

    auto drawCapBtn = [&](const UiRect& br, const UiIcon icon, const UiTitleBarPart part, const bool isClose) {
        if (!br.valid()) return;
        const bool hov = (hoveredPart_ == part);
        const bool pre = (pressedPart_ == part);
        if (pre || hov) {
            const ThemeColor bg = isClose
                    ? (pre ? ctx.theme.closePressedBg : ctx.theme.closeHoverBg)
                    : (pre ? ctx.theme.itemPressed : ctx.theme.itemHover);
            mb.rect(br, bg);
        }
        const ThemeColor fg = (isClose && (hov || pre))
                ? ThemeColor{255, 255, 255, 255}
                : ctx.theme.iconDefault;
        drawUiIcon(mb, ctx.font, icon, dip(10.5f, dpi),
                (br.x0 + br.x1) * 0.5f, (br.y0 + br.y1) * 0.5f, fg, dpi, nullptr, barBg);
    };

    drawCapBtn(btnMinimize, UiIcon::Minimize, UiTitleBarPart::Minimize, false);
    drawCapBtn(btnMaximize, maximized ? UiIcon::Restore : UiIcon::Maximize, UiTitleBarPart::Maximize, false);
    drawCapBtn(btnClose, UiIcon::Close, UiTitleBarPart::Close, true);
}
