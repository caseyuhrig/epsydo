#include "ui/ui_tree_view.hpp"
#include "ui/ui_icons.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

void TreeViewLayout::computeExplicit(const LayoutContext& ctx) {
    tree_.rowHeight = dip(28.0f, ctx.dpiScale);
    tree_.maxScrollY = 0.0f;
    if (tree_.scrollbar != nullptr) tree_.scrollbar->clear();
    if (!ctx.bounds.valid()) return;

    const size_t count = (tree_.rows != nullptr) ? tree_.rows->size() : 0;
    const float contentH = static_cast<float>(count) * tree_.rowHeight + dip(12.0f, ctx.dpiScale);
    tree_.maxScrollY = std::max(0.0f, contentH - ctx.bounds.height());
    if (tree_.scrollbar != nullptr) {
        tree_.scrollbar->compute(ctx.bounds, ctx.dpiScale, tree_.scrollY, tree_.maxScrollY, ctx.bounds.height());
    }
}

UiTreeView::UiTreeView() {
    setFocusable(true);
    scrollbar = emplaceChild<UiScrollbar>();
    setLayoutManager(std::make_unique<TreeViewLayout>(*this));
}

UiTreeHit UiTreeView::hitTestPart(const float px, const float py) const {
    const UiRect& paneRect = bounds();
    if (!visible() || !paneRect.valid() || !paneRect.contains(px, py)) return {};

    if (scrollbar != nullptr) {
        if (const UiScrollbarPart sbPart = scrollbar->hitTestPart(px, py); sbPart != UiScrollbarPart::None) {
            return {UiTreeHit::Kind::Scrollbar, -1, 0, sbPart};
        }
    }

    if (rows == nullptr || rowHeight <= 1.0f) return {};
    const float dpiScale = (getLayoutManager() != nullptr) ? getLayoutManager()->lastContext().dpiScale : 1.0f;
    const float relY = (py - paneRect.y0 - dip(6.0f, dpiScale)) + scrollY;
    if (relY < 0.0f) return {};
    const int rowIdx = static_cast<int>(std::floor(relY / rowHeight));
    if (rowIdx < 0 || static_cast<size_t>(rowIdx) >= rows->size()) return {};

    const UiTreeRow& row = (*rows)[static_cast<size_t>(rowIdx)];
    const float indent = dip(10.0f + static_cast<float>(row.depth) * 14.0f, dpiScale);
    const float chevX1 = paneRect.x0 + indent + dip(18.0f, dpiScale);
    if (row.hasChildren && px >= paneRect.x0 + indent - dip(4.0f, dpiScale) && px <= chevX1) {
        return {UiTreeHit::Kind::ToggleExpand, rowIdx, row.nodeId, UiScrollbarPart::None};
    }
    return {UiTreeHit::Kind::Activate, rowIdx, row.nodeId, UiScrollbarPart::None};
}

platform::CursorShape UiTreeView::cursorShape() const {
    return (hoveredRowIndex >= 0) ? platform::CursorShape::Hand : platform::CursorShape::Arrow;
}

bool UiTreeView::onMouseMove(const float x, const float y) {
    const UiTreeHit hit = hitTestPart(x, y);
    const int nextRow = (hit.kind == UiTreeHit::Kind::Activate || hit.kind == UiTreeHit::Kind::ToggleExpand)
            ? hit.rowIndex : -1;
    if (nextRow != hoveredRowIndex) {
        hoveredRowIndex = nextRow;
        markDirty();
    }
    return nextRow >= 0;
}

bool UiTreeView::onMouseDown(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft && button != ui_input::kMouseMiddle) return false;
    const UiTreeHit hit = hitTestPart(x, y);
    if (hit.kind != UiTreeHit::Kind::Activate && hit.kind != UiTreeHit::Kind::ToggleExpand) return false;
    pressedKind_ = hit.kind;
    pressedNodeId_ = hit.nodeId;
    pressedMiddle_ = (button == ui_input::kMouseMiddle);
    markDirty();
    return true;
}

bool UiTreeView::onMouseUp(const float x, const float y, const int button, const int) {
    const bool middle = (button == ui_input::kMouseMiddle);
    if ((button != ui_input::kMouseLeft && !middle) || pressedKind_ == UiTreeHit::Kind::None || middle != pressedMiddle_) return false;
    const UiTreeHit::Kind armedKind = pressedKind_;
    const uint64_t armedNode = pressedNodeId_;
    pressedKind_ = UiTreeHit::Kind::None;
    pressedNodeId_ = 0;
    pressedMiddle_ = false;
    markDirty();
    const UiTreeHit hit = hitTestPart(x, y);
    if (hit.kind == armedKind && hit.nodeId == armedNode) {
        if (armedKind == UiTreeHit::Kind::ToggleExpand && !middle) {
            if (onToggleExpand) onToggleExpand(armedNode);
        } else {
            if (onActivate) onActivate(armedNode, middle);
        }
    }
    return true;
}

void UiTreeView::onMouseLeave() {
    if (hoveredRowIndex != -1 || pressedKind_ != UiTreeHit::Kind::None) {
        hoveredRowIndex = -1;
        pressedKind_ = UiTreeHit::Kind::None;
        pressedNodeId_ = 0;
        pressedMiddle_ = false;
        markDirty();
    }
}

bool UiTreeView::onScroll(const float, const float dy) {
    if (onScrollWheel && dy != 0.0f) {
        onScrollWheel(dy);
        return true;
    }
    return false;
}

void UiTreeView::clearInteractionForNode(const uint64_t nodeId) {
    if (pressedNodeId_ == nodeId) {
        pressedKind_ = UiTreeHit::Kind::None;
        pressedNodeId_ = 0;
        pressedMiddle_ = false;
    }
    if (rows != nullptr && hoveredRowIndex >= 0 &&
        static_cast<size_t>(hoveredRowIndex) < rows->size() &&
        (*rows)[static_cast<size_t>(hoveredRowIndex)].nodeId == nodeId) {
        hoveredRowIndex = -1;
    }
}

void UiTreeView::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    const UiRect& paneRect = bounds();
    if (!paneRect.valid()) return;
    mb.rect(paneRect, ctx.theme.navPaneBg);
    const float s = ctx.dpiScale;
    const float padTop = dip(6.0f, s);
    const float rowPadX = dip(6.0f, s);
    const float rowRight = (scrollbar != nullptr && scrollbar->track.valid())
            ? (scrollbar->track.x0 - dip(4.0f, s))
            : (paneRect.x1 - dip(6.0f, s));
    const float navIconSz = dip(16.0f, s);
    const UiRect navClip{paneRect.x0, paneRect.y0, rowRight, paneRect.y1};

    if (rows != nullptr) {
        for (size_t i = 0; i < rows->size(); i++) {
            const UiTreeRow& row = (*rows)[i];
            const float y0 = paneRect.y0 + padTop + static_cast<float>(i) * rowHeight - scrollY;
            const float y1 = y0 + rowHeight;
            if (y1 <= paneRect.y0 || y0 >= paneRect.y1) continue;

            const UiRect rowRect{
                paneRect.x0 + rowPadX,
                std::max(y0, paneRect.y0),
                rowRight,
                std::min(y1, paneRect.y1)
            };
            if (!rowRect.valid()) continue;

            if (row.selected) {
                mb.rect(rowRect, ctx.theme.itemSelected, dip(4.0f, s));
            } else if (hoveredRowIndex == static_cast<int>(i)) {
                mb.rect(rowRect, ctx.theme.itemHover, dip(4.0f, s));
            }

            const float cy = (y0 + y1) * 0.5f;
            const float indent = dip(10.0f + static_cast<float>(row.depth) * 14.0f, s);
            const float chevCx = paneRect.x0 + indent + dip(6.0f, s);
            if (row.hasChildren) {
                drawUiIcon(mb, ctx.font, row.expanded ? UiIcon::ChevronDown : UiIcon::ChevronRight,
                        dip(9.5f, s), chevCx, cy, ctx.theme.iconMuted, s, &navClip);
            }

            float contentX = paneRect.x0 + indent + dip(18.0f, s);
            if (row.iconLayer >= 0 && cy - navIconSz * 0.5f >= paneRect.y0 && cy + navIconSz * 0.5f <= paneRect.y1 &&
                contentX + navIconSz <= rowRight) {
                mb.iconQuad(contentX, cy - navIconSz * 0.5f, contentX + navIconSz, cy + navIconSz * 0.5f, row.iconLayer);
            }
            contentX += navIconSz + dip(8.0f, s);

            const float pinReserve = row.isPinned ? dip(20.0f, s) : dip(6.0f, s);
            const float textMaxW = std::max(0.0f, rowRight - contentX - pinReserve);
            const std::string label = ctx.font.truncateToWidth(row.label, UiFontSize::Regular, textMaxW);
            mb.text(ctx.font, label, UiFontSize::Regular, contentX, y0, rowHeight, true,
                    ctx.theme.textPrimary, &navClip);

            if (row.isPinned) {
                drawUiIcon(mb, ctx.font, UiIcon::Pin, dip(11.0f, s), rowRight - dip(10.0f, s), cy,
                        ctx.theme.iconMuted, s, &navClip);
            }
        }
    }
}
