#include "ui/container_layouts.hpp"

#include <algorithm>
#include <vector>

void BoxLayout::layout(const LayoutContext& ctx) {
    const float s = ctx.dpiScale;
    const float pad = dip(paddingDip_, s);
    const float gap = dip(spacingDip_, s);
    const UiRect inner{
        ctx.bounds.x0 + pad,
        ctx.bounds.y0 + pad,
        std::max(ctx.bounds.x0 + pad, ctx.bounds.x1 - pad),
        std::max(ctx.bounds.y0 + pad, ctx.bounds.y1 - pad),
    };

    std::vector<UiControl*> visible;
    visible.reserve(owner_.children().size());
    for (const auto& c : owner_.children()) {
        if (c != nullptr && c->visible()) {
            visible.push_back(c.get());
        }
    }
    if (visible.empty()) {
        markClean(ctx);
        return;
    }

    const bool horiz = (axis_ == UiAxis::Horizontal);
    const float mainTotal = horiz ? inner.width() : inner.height();
    const float crossTotal = horiz ? inner.height() : inner.width();
    const float totalGap = (visible.size() > 1) ? gap * static_cast<float>(visible.size() - 1) : 0.0f;
    const float usableMain = std::max(0.0f, mainTotal - totalGap);

    float fixedSum = 0.0f;
    float flexSum = 0.0f;
    std::vector<float> sizes(visible.size(), 0.0f);
    for (size_t i = 0; i < visible.size(); i++) {
        const UiSizeHint& h = visible[i]->sizeHint();
        if (h.flex > 0.0f) {
            flexSum += h.flex;
        } else {
            const float pref = dip(horiz ? h.preferredW : h.preferredH, s);
            const float minS = dip(horiz ? h.minW : h.minH, s);
            const float maxS = dip(horiz ? h.maxW : h.maxH, s);
            sizes[i] = std::clamp(pref, minS, std::max(minS, maxS));
            fixedSum += sizes[i];
        }
    }

    const float flexRemain = std::max(0.0f, usableMain - fixedSum);
    if (flexSum > 0.0f) {
        for (size_t i = 0; i < visible.size(); i++) {
            const UiSizeHint& h = visible[i]->sizeHint();
            if (h.flex <= 0.0f) continue;
            const float share = flexRemain * (h.flex / flexSum);
            const float minS = dip(horiz ? h.minW : h.minH, s);
            const float maxS = dip(horiz ? h.maxW : h.maxH, s);
            sizes[i] = std::clamp(share, minS, std::max(minS, maxS));
        }
    }

    float cursor = horiz ? inner.x0 : inner.y0;
    for (size_t i = 0; i < visible.size(); i++) {
        UiControl* child = visible[i];
        const UiSizeHint& h = child->sizeHint();
        const float mainSz = sizes[i];

        float crossSz = crossTotal;
        if (crossAlign_ != UiCrossAlign::Stretch) {
            const float prefCross = dip(horiz ? h.preferredH : h.preferredW, s);
            if (prefCross > 0.0f) {
                crossSz = std::min(crossTotal, prefCross);
            }
        }
        float crossPos = horiz ? inner.y0 : inner.x0;
        if (crossAlign_ == UiCrossAlign::Center) {
            crossPos += (crossTotal - crossSz) * 0.5f;
        } else if (crossAlign_ == UiCrossAlign::End) {
            crossPos += (crossTotal - crossSz);
        }

        UiRect childRect = horiz
                ? UiRect{cursor, crossPos, cursor + mainSz, crossPos + crossSz}
                : UiRect{crossPos, cursor, crossPos + crossSz, cursor + mainSz};

        LayoutContext childCtx = ctx;
        childCtx.bounds = childRect;
        child->layout(childCtx);
        cursor += mainSz + gap;
    }

    markClean(ctx);
}

void DockLayout::setDock(const UiControl* child, const UiDock dock) {
    docks_[child] = dock;
    invalidate();
}

UiDock DockLayout::dockOf(const UiControl* child) const {
    const auto it = docks_.find(child);
    return (it != docks_.end()) ? it->second : UiDock::Fill;
}

void DockLayout::layout(const LayoutContext& ctx) {
    const float s = ctx.dpiScale;
    const float pad = dip(paddingDip_, s);
    const float gap = dip(spacingDip_, s);
    UiRect rem{
        ctx.bounds.x0 + pad,
        ctx.bounds.y0 + pad,
        std::max(ctx.bounds.x0 + pad, ctx.bounds.x1 - pad),
        std::max(ctx.bounds.y0 + pad, ctx.bounds.y1 - pad),
    };

    std::vector<UiControl*> fillChildren;
    for (const auto& c : owner_.children()) {
        if (c == nullptr || !c->visible()) continue;
        UiControl* child = c.get();
        const UiDock dock = dockOf(child);
        if (dock == UiDock::Fill) {
            fillChildren.push_back(child);
            continue;
        }
        const UiSizeHint& h = child->sizeHint();
        UiRect childRect{};
        if (dock == UiDock::Top) {
            const float bh = std::min(rem.height(), std::max(0.0f, dip(h.preferredH, s)));
            childRect = {rem.x0, rem.y0, rem.x1, rem.y0 + bh};
            rem.y0 = std::min(rem.y1, childRect.y1 + gap);
        } else if (dock == UiDock::Bottom) {
            const float bh = std::min(rem.height(), std::max(0.0f, dip(h.preferredH, s)));
            childRect = {rem.x0, rem.y1 - bh, rem.x1, rem.y1};
            rem.y1 = std::max(rem.y0, childRect.y0 - gap);
        } else if (dock == UiDock::Left) {
            const float bw = std::min(rem.width(), std::max(0.0f, dip(h.preferredW, s)));
            childRect = {rem.x0, rem.y0, rem.x0 + bw, rem.y1};
            rem.x0 = std::min(rem.x1, childRect.x1 + gap);
        } else if (dock == UiDock::Right) {
            const float bw = std::min(rem.width(), std::max(0.0f, dip(h.preferredW, s)));
            childRect = {rem.x1 - bw, rem.y0, rem.x1, rem.y1};
            rem.x1 = std::max(rem.x0, childRect.x0 - gap);
        }
        LayoutContext childCtx = ctx;
        childCtx.bounds = childRect;
        child->layout(childCtx);
    }

    for (UiControl* child : fillChildren) {
        LayoutContext childCtx = ctx;
        childCtx.bounds = rem;
        child->layout(childCtx);
    }

    markClean(ctx);
}

void SplitLayout::layout(const LayoutContext& ctx) {
    splitterRect_ = {};
    collapsed_ = false;

    std::vector<UiControl*> visible;
    for (const auto& c : owner_.children()) {
        if (c != nullptr && c->visible()) {
            visible.push_back(c.get());
            if (visible.size() == 2) break;
        }
    }
    if (visible.empty()) {
        markClean(ctx);
        return;
    }
    if (visible.size() == 1) {
        LayoutContext childCtx = ctx;
        childCtx.bounds = ctx.bounds;
        visible[0]->layout(childCtx);
        markClean(ctx);
        return;
    }

    UiControl* first = visible[0];
    UiControl* second = visible[1];
    const float s = ctx.dpiScale;
    const bool horiz = (axis_ == UiAxis::Horizontal);
    const float span = horiz ? ctx.bounds.width() : ctx.bounds.height();

    if (collapseBelowDip > 0.0f && span < dip(collapseBelowDip, s)) {
        collapsed_ = true;
        LayoutContext emptyCtx = ctx;
        emptyCtx.bounds = {};
        first->layout(emptyCtx);

        LayoutContext fullCtx = ctx;
        fullCtx.bounds = ctx.bounds;
        second->layout(fullCtx);
        markClean(ctx);
        return;
    }

    const float minFirst = dip(minFirstDip, s);
    const float maxFirst = std::max(minFirst, span * maxFirstFraction);
    const float firstSize = std::clamp(dip(splitPosDip, s), minFirst, maxFirst);
    const float halfHit = dip(splitterHitHalfDip, s);

    UiRect firstRect{};
    UiRect secondRect{};
    if (horiz) {
        const float splitX = ctx.bounds.x0 + firstSize;
        firstRect = {ctx.bounds.x0, ctx.bounds.y0, splitX, ctx.bounds.y1};
        splitterRect_ = {splitX - halfHit, ctx.bounds.y0, splitX + halfHit, ctx.bounds.y1};
        secondRect = {std::min(ctx.bounds.x1, splitX + dividerPx), ctx.bounds.y0, ctx.bounds.x1, ctx.bounds.y1};
    } else {
        const float splitY = ctx.bounds.y0 + firstSize;
        firstRect = {ctx.bounds.x0, ctx.bounds.y0, ctx.bounds.x1, splitY};
        splitterRect_ = {ctx.bounds.x0, splitY - halfHit, ctx.bounds.x1, splitY + halfHit};
        secondRect = {ctx.bounds.x0, std::min(ctx.bounds.y1, splitY + dividerPx), ctx.bounds.x1, ctx.bounds.y1};
    }

    LayoutContext firstCtx = ctx;
    firstCtx.bounds = firstRect;
    first->layout(firstCtx);

    LayoutContext secondCtx = ctx;
    secondCtx.bounds = secondRect;
    second->layout(secondCtx);

    markClean(ctx);
}
