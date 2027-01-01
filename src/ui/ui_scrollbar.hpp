#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <functional>

enum class UiScrollbarPart {
    None,
    Up,
    Down,
    Track,
};

class UiScrollbar;

// Default explicit layout for a slim Windows 11-style vertical scrollbar
// (up/down arrow buttons + track + proportionally sized thumb).
class ScrollbarLayout final : public ExplicitLayout {
public:
    explicit ScrollbarLayout(UiScrollbar& scrollbar) : scrollbar_(scrollbar) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiScrollbar& scrollbar_;
};

// Reusable slim Windows 11-style vertical scrollbar control (up/down arrows + rounded thumb,
// no track fill) inheriting UiControl with pluggable LayoutManager, hit-testing, and drag math.
class UiScrollbar : public UiControl {
public:
    UiScrollbar();
    ~UiScrollbar() override = default;

    // Input scroll metrics consumed by the active LayoutManager.
    double scrollY = 0.0;
    double maxScrollY = 0.0;
    double viewportH = 1.0;

    // Interactive visual state used by renderSelf().
    bool dragging = false;
    UiScrollbarPart hoveredPart = UiScrollbarPart::None;

    // Computed interactive sub-part rects.
    UiRect up;
    UiRect down;
    UiRect track;
    UiRect thumb;

    // Callbacks invoked on scrollbar interaction (arrow click, track jump, thumb drag).
    std::function<void(double newScrollY)> onScrollChanged;
    std::function<double()> arrowStepProvider;

    bool valid() const { return track.valid() && thumb.valid(); }
    void clear();

    void setScrollMetrics(double curScrollY, double curMaxScrollY, double curViewportH);

    // Convenience helper: updates scroll metrics and runs UiControl::layout().
    void compute(const UiRect& container, float dpiScale,
                 double curScrollY, double curMaxScrollY, double curViewportH);

    UiScrollbarPart hitTestPart(float px, float py) const;
    UiControl* hitTest(float px, float py) override;
    platform::CursorShape cursorShape() const override { return platform::CursorShape::Arrow; }
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    void onMouseLeave() override;

    // Converts a desired thumb top coordinate into a clamped scroll offset in [0, maxScrollY].
    double scrollForThumbTop(float desiredThumbY0, double curMaxScrollY) const;

    // Starts a mouse drag on the track/thumb. Sets outDragOffsetY, and returns true with
    // outJumpScrollY populated if the user clicked the track outside the thumb.
    bool beginDrag(float mouseY, double curMaxScrollY, float& outDragOffsetY, double& outJumpScrollY) const;

    void draw(UiMeshBuilder& mb, UiFontAtlas& font, const Theme& theme,
              float dpiScale, bool isDragging, UiScrollbarPart hovPart) const;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    float dragOffsetY_ = 0.0f;
};
