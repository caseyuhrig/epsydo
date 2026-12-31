#pragma once

#include "ui/container_layouts.hpp"
#include "ui/ui_control.hpp"

// Reusable two-pane resizable split control backed by SplitLayout (e.g., navigation sidebar | content).
class UiSplitPane : public UiControl {
public:
    explicit UiSplitPane(UiAxis axis = UiAxis::Horizontal);
    ~UiSplitPane() override = default;

    SplitLayout& splitLayout() { return *splitLayout_; }
    const SplitLayout& splitLayout() const { return *splitLayout_; }

    const UiRect& splitterRect() const { return splitLayout_->splitterRect(); }
    bool isCollapsed() const { return splitLayout_->isCollapsed(); }
    bool hitTestSplitter(float px, float py) const;

    bool drawDivider = true;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    SplitLayout* splitLayout_ = nullptr;
};
