#include "ui/ui_split_pane.hpp"
#include "ui/ui_window_host.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

UiSplitPane::UiSplitPane(const UiAxis axis) {
    auto lm = std::make_unique<SplitLayout>(*this, axis);
    splitLayout_ = lm.get();
    setLayoutManager(std::move(lm));
}

bool UiSplitPane::hitTestSplitter(const float px, const float py) const {
    if (!visible() || isCollapsed()) return false;
    const UiRect& sr = splitterRect();
    return sr.valid() && sr.contains(px, py);
}

UiControl* UiSplitPane::hitTest(const float px, const float py) {
    if (!visible() || !bounds().valid() || !bounds().contains(px, py)) {
        return nullptr;
    }
    if (hitTestSplitter(px, py)) {
        return this;
    }
    return UiControl::hitTest(px, py);
}

platform::CursorShape UiSplitPane::cursorShape() const {
    return (dragging_ || splitterHovered_) ? platform::CursorShape::ResizeEW : platform::CursorShape::Arrow;
}

bool UiSplitPane::onMouseMove(const float x, const float y) {
    if (dragging_) {
        if (!platform::isPrimaryMouseButtonDown()) {
            dragging_ = false;
            releasePointer();
            if (onSplitChanged) onSplitChanged(splitLayout_->splitPosDip);
            return true;
        }
        const float dpi = (windowHost() != nullptr) ? std::clamp(windowHost()->uiDpiScale(), 1.0f, 3.0f) : 1.0f;
        const float minDip = std::max(40.0f, splitLayout_->minFirstDip);
        const float maxDip = std::max(minDip, maxDragFirstDip);
        const float newDip = std::clamp(std::round((x - bounds().x0) / dpi), minDip, maxDip);
        if (std::abs(newDip - splitLayout_->splitPosDip) >= 0.5f) {
            splitLayout_->splitPosDip = newDip;
            if (onSplitChanging) onSplitChanging(newDip);
        }
        return true;
    }
    splitterHovered_ = hitTestSplitter(x, y);
    return splitterHovered_;
}

bool UiSplitPane::onMouseDown(const float x, const float y, const int button, const int) {
    if (button == ui_input::kMouseLeft && hitTestSplitter(x, y)) {
        dragging_ = true;
        splitterHovered_ = true;
        capturePointer();
        return true;
    }
    return false;
}

bool UiSplitPane::onMouseUp(const float, const float, const int button, const int) {
    if (button == ui_input::kMouseLeft && dragging_) {
        dragging_ = false;
        releasePointer();
        if (onSplitChanged) onSplitChanged(splitLayout_->splitPosDip);
        return true;
    }
    return false;
}

void UiSplitPane::onMouseLeave() {
    if (!dragging_) {
        splitterHovered_ = false;
    }
}

void UiSplitPane::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    if (!drawDivider || isCollapsed() || !splitterRect().valid() || children().size() < 2) return;
    const UiControl* first = children()[0].get();
    if (first == nullptr || !first->visible() || !first->bounds().valid()) return;
    const UiRect& fr = first->bounds();
    if (splitLayout_->dividerPx > 0.0f) {
        mb.rect(fr.x1, fr.y0, fr.x1 + splitLayout_->dividerPx, fr.y1, ctx.theme.subtleDivider);
    }
}
