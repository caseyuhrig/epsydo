#include "ui/ui_scrollbar.hpp"
#include "ui/ui_icons.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

void ScrollbarLayout::computeExplicit(const LayoutContext& ctx) {
    scrollbar_.clear();
    if (scrollbar_.maxScrollY <= 0.5 || !ctx.bounds.valid()) return;

    const float dpiScale = ctx.dpiScale;
    const UiRect& container = ctx.bounds;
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

    scrollbar_.up = {x0, y0, x1, y0 + arrowH};
    scrollbar_.down = {x0, y1 - arrowH, x1, y1};
    scrollbar_.track = {x0, trackY0, x1, trackY1};

    const float trackH = trackY1 - trackY0;
    const double safeViewportH = std::max(1.0, scrollbar_.viewportH);
    const double contentH = scrollbar_.maxScrollY + safeViewportH;
    const float minThumbH = std::min(dip(24.0f, dpiScale), trackH);
    const float thumbH = std::clamp(
            static_cast<float>(trackH * (safeViewportH / contentH)),
            minThumbH, trackH);
    const float frac = static_cast<float>(std::clamp(scrollbar_.scrollY / scrollbar_.maxScrollY, 0.0, 1.0));
    const float ty0 = scrollbar_.track.y0 + frac * (trackH - thumbH);
    scrollbar_.thumb = {x0, ty0, x1, ty0 + thumbH};
}

UiScrollbar::UiScrollbar() {
    setLayoutManager(std::make_unique<ScrollbarLayout>(*this));
}

void UiScrollbar::clear() {
    up = {};
    down = {};
    track = {};
    thumb = {};
}

void UiScrollbar::setScrollMetrics(
        const double curScrollY, const double curMaxScrollY, const double curViewportH) {
    scrollY = curScrollY;
    maxScrollY = curMaxScrollY;
    viewportH = curViewportH;
}

void UiScrollbar::compute(
        const UiRect& container, const float dpiScale,
        const double curScrollY, const double curMaxScrollY, const double curViewportH) {
    setScrollMetrics(curScrollY, curMaxScrollY, curViewportH);
    LayoutContext ctx;
    ctx.bounds = container;
    ctx.dpiScale = dpiScale;
    layout(ctx);
}

UiScrollbarPart UiScrollbar::hitTestPart(const float px, const float py) const {
    if (!visible()) return UiScrollbarPart::None;
    if (up.valid() && up.contains(px, py)) return UiScrollbarPart::Up;
    if (down.valid() && down.contains(px, py)) return UiScrollbarPart::Down;
    if (track.valid() && track.contains(px, py)) return UiScrollbarPart::Track;
    return UiScrollbarPart::None;
}

UiControl* UiScrollbar::hitTest(const float px, const float py) {
    return (hitTestPart(px, py) != UiScrollbarPart::None) ? this : nullptr;
}

bool UiScrollbar::onMouseMove(const float x, const float y) {
    if (dragging) {
        if (!platform::isPrimaryMouseButtonDown()) {
            dragging = false;
            releasePointer();
            markDirty();
            return true;
        }
        const double next = scrollForThumbTop(y - dragOffsetY_, maxScrollY);
        if (onScrollChanged) {
            onScrollChanged(next);
        }
        return true;
    }
    const UiScrollbarPart nextHov = hitTestPart(x, y);
    if (nextHov != hoveredPart) {
        hoveredPart = nextHov;
        markDirty();
    }
    return nextHov != UiScrollbarPart::None;
}

bool UiScrollbar::onMouseDown(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft) return false;
    const UiScrollbarPart part = hitTestPart(x, y);
    if (part == UiScrollbarPart::None) return false;
    if (part == UiScrollbarPart::Up || part == UiScrollbarPart::Down) {
        const double step = arrowStepProvider ? arrowStepProvider() : 48.0;
        const double delta = (part == UiScrollbarPart::Up) ? -step : step;
        const double next = std::clamp(scrollY + delta, 0.0, maxScrollY);
        if (onScrollChanged) {
            onScrollChanged(next);
        }
    } else {
        dragging = true;
        capturePointer();
        double jumpY = 0.0;
        if (beginDrag(y, maxScrollY, dragOffsetY_, jumpY) && onScrollChanged) {
            onScrollChanged(jumpY);
        }
    }
    markDirty();
    return true;
}

bool UiScrollbar::onMouseUp(const float, const float, const int button, const int) {
    if (button == ui_input::kMouseLeft && dragging) {
        dragging = false;
        releasePointer();
        markDirty();
        return true;
    }
    return false;
}

void UiScrollbar::onMouseLeave() {
    if (!dragging && hoveredPart != UiScrollbarPart::None) {
        hoveredPart = UiScrollbarPart::None;
        markDirty();
    }
}

double UiScrollbar::scrollForThumbTop(const float desiredThumbY0, const double curMaxScrollY) const {
    if (!valid() || curMaxScrollY <= 0.0) return 0.0;
    const float travel = std::max(1.0f, track.height() - thumb.height());
    const double frac = std::clamp(
            static_cast<double>(desiredThumbY0 - track.y0) / static_cast<double>(travel), 0.0, 1.0);
    return frac * curMaxScrollY;
}

bool UiScrollbar::beginDrag(
        const float mouseY, const double curMaxScrollY,
        float& outDragOffsetY, double& outJumpScrollY) const {
    if (thumb.valid() && mouseY >= thumb.y0 && mouseY <= thumb.y1) {
        outDragOffsetY = mouseY - thumb.y0;
        return false;
    }
    outDragOffsetY = thumb.height() * 0.5f;
    outJumpScrollY = scrollForThumbTop(mouseY - outDragOffsetY, curMaxScrollY);
    return true;
}

void UiScrollbar::draw(
        UiMeshBuilder& mb, UiFontAtlas& font, const Theme& theme,
        const float dpiScale, const bool isDragging, const UiScrollbarPart hovPart) const {
    if (!valid()) return;
    const bool hot = isDragging || hovPart != UiScrollbarPart::None;
    const ThemeColor sbCol = hot ? theme.scrollbarThumbHover : theme.scrollbarThumb;
    const float pillW = hot ? dip(5.0f, dpiScale) : dip(3.0f, dpiScale);
    const float cx = (thumb.x0 + thumb.x1) * 0.5f;
    mb.rect(cx - pillW * 0.5f, thumb.y0,
            cx + pillW * 0.5f, thumb.y1, sbCol, pillW * 0.5f);

    const float upCx = (up.x0 + up.x1) * 0.5f;
    const float upCy = (up.y0 + up.y1) * 0.5f;
    const float dnCx = (down.x0 + down.x1) * 0.5f;
    const float dnCy = (down.y0 + down.y1) * 0.5f;
    const ThemeColor upCol = (hovPart == UiScrollbarPart::Up) ? theme.textPrimary : sbCol;
    const ThemeColor dnCol = (hovPart == UiScrollbarPart::Down) ? theme.textPrimary : sbCol;
    drawUiIcon(mb, font, UiIcon::ScrollUp, dip(7.5f, dpiScale), upCx, upCy, upCol, dpiScale);
    drawUiIcon(mb, font, UiIcon::ScrollDown, dip(7.5f, dpiScale), dnCx, dnCy, dnCol, dpiScale);
}

void UiScrollbar::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    draw(mb, ctx.font, ctx.theme, ctx.dpiScale, dragging, hoveredPart);
}
