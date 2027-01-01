#pragma once

#include "ui/container_layouts.hpp"
#include "ui/ui_control.hpp"

#include <functional>

// Reusable two-pane resizable split control backed by SplitLayout (e.g., navigation sidebar | content).
class UiSplitPane : public UiControl {
public:
    explicit UiSplitPane(UiAxis axis = UiAxis::Horizontal);
    ~UiSplitPane() override = default;

    SplitLayout& splitLayout() { return *splitLayout_; }
    const SplitLayout& splitLayout() const { return *splitLayout_; }

    const UiRect& splitterRect() const { return splitLayout_->splitterRect(); }
    bool isCollapsed() const { return splitLayout_->isCollapsed(); }
    bool isDragging() const { return dragging_; }
    bool hitTestSplitter(float px, float py) const;

    UiControl* hitTest(float px, float py) override;
    platform::CursorShape cursorShape() const override;
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    void onMouseLeave() override;

    bool drawDivider = true;
    float maxDragFirstDip = 520.0f;
    std::function<void(float newFirstDip)> onSplitChanging;
    std::function<void(float finalFirstDip)> onSplitChanged;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    SplitLayout* splitLayout_ = nullptr;
    bool dragging_ = false;
    bool splitterHovered_ = false;
};
