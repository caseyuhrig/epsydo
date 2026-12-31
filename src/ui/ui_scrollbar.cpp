#include "ui/ui_scrollbar.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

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

UiScrollbar::UiScrollbar()
        : layoutManager_(std::make_unique<ScrollbarLayout>(*this)) {}

void UiScrollbar::clear() {
    up = {};
    down = {};
    track = {};
    thumb = {};
}

void UiScrollbar::setLayoutManager(std::unique_ptr<LayoutManager> lm) {
    layoutManager_ = std::move(lm);
    if (layoutManager_ != nullptr) {
        layoutManager_->invalidate();
    }
}

void UiScrollbar::setScrollMetrics(
        const double curScrollY, const double curMaxScrollY, const double curViewportH) {
    scrollY = curScrollY;
    maxScrollY = curMaxScrollY;
    viewportH = curViewportH;
}

void UiScrollbar::layout(const LayoutContext& ctx) {
    if (layoutManager_ != nullptr) {
        layoutManager_->layout(ctx);
    }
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

UiScrollbarPart UiScrollbar::hitTest(const float px, const float py) const {
    if (up.valid() && up.contains(px, py)) return UiScrollbarPart::Up;
    if (down.valid() && down.contains(px, py)) return UiScrollbarPart::Down;
    if (track.valid() && track.contains(px, py)) return UiScrollbarPart::Track;
    return UiScrollbarPart::None;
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
