#pragma once

#include "ui/layout_manager.hpp"
#include "ui/ui_control.hpp"

#include <unordered_map>

enum class UiAxis {
    Horizontal,
    Vertical,
};

enum class UiCrossAlign {
    Stretch,
    Start,
    Center,
    End,
};

enum class UiDock {
    Fill,
    Top,
    Bottom,
    Left,
    Right,
};

// Linear container LayoutManager (VBox / HBox) supporting fixed DIP sizes, min/max clamping,
// proportional flex stretching, padding, spacing, and cross-axis alignment.
class BoxLayout final : public LayoutManager {
public:
    BoxLayout(
            UiControl& owner,
            UiAxis axis,
            float spacingDip = 0.0f,
            float paddingDip = 0.0f,
            UiCrossAlign crossAlign = UiCrossAlign::Stretch)
            : owner_(owner)
            , axis_(axis)
            , spacingDip_(spacingDip)
            , paddingDip_(paddingDip)
            , crossAlign_(crossAlign) {}

    UiAxis axis() const { return axis_; }
    void setSpacingDip(const float dipVal) { spacingDip_ = dipVal; invalidate(); }
    void setPaddingDip(const float dipVal) { paddingDip_ = dipVal; invalidate(); }
    void setCrossAlign(const UiCrossAlign align) { crossAlign_ = align; invalidate(); }

    void layout(const LayoutContext& ctx) override;

private:
    UiControl& owner_;
    UiAxis axis_;
    float spacingDip_ = 0.0f;
    float paddingDip_ = 0.0f;
    UiCrossAlign crossAlign_ = UiCrossAlign::Stretch;
};

// Edge-docking container LayoutManager (Top / Bottom / Left / Right / Fill) suited for
// standard application window frames (title bar, toolbars, sidebars, status bar, content).
class DockLayout final : public LayoutManager {
public:
    explicit DockLayout(UiControl& owner, float paddingDip = 0.0f, float spacingDip = 0.0f)
            : owner_(owner), paddingDip_(paddingDip), spacingDip_(spacingDip) {}

    void setDock(const UiControl* child, UiDock dock);
    UiDock dockOf(const UiControl* child) const;

    void layout(const LayoutContext& ctx) override;

private:
    UiControl& owner_;
    float paddingDip_ = 0.0f;
    float spacingDip_ = 0.0f;
    std::unordered_map<const UiControl*, UiDock> docks_;
};

// Two-pane resizable split LayoutManager (e.g., navigation sidebar | content grid) with
// min/max clamping, narrow-width auto-collapse, and computed draggable splitter handle rect.
class SplitLayout final : public LayoutManager {
public:
    explicit SplitLayout(UiControl& owner, UiAxis axis = UiAxis::Horizontal)
            : owner_(owner), axis_(axis) {}

    float splitPosDip = 232.0f;
    float minFirstDip = 140.0f;
    float maxFirstFraction = 0.45f;
    float collapseBelowDip = 420.0f;
    float splitterHitHalfDip = 3.0f;
    float dividerPx = 1.0f;

    const UiRect& splitterRect() const { return splitterRect_; }
    bool isCollapsed() const { return collapsed_; }

    void layout(const LayoutContext& ctx) override;

private:
    UiControl& owner_;
    UiAxis axis_ = UiAxis::Horizontal;
    UiRect splitterRect_{};
    bool collapsed_ = false;
};
