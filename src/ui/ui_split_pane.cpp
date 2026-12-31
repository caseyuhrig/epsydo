#include "ui/ui_split_pane.hpp"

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

void UiSplitPane::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    if (!drawDivider || isCollapsed() || !splitterRect().valid() || children().size() < 2) return;
    const UiControl* first = children()[0].get();
    if (first == nullptr || !first->visible() || !first->bounds().valid()) return;
    const UiRect& fr = first->bounds();
    if (splitLayout_->dividerPx > 0.0f) {
        mb.rect(fr.x1, fr.y0, fr.x1 + splitLayout_->dividerPx, fr.y1, ctx.theme.subtleDivider);
    }
}
