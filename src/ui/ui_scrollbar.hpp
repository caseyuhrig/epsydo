#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <memory>

enum class UiScrollbarPart {
    None,
    Up,
    Down,
    Track,
};

struct UiScrollbar;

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

// Reusable slim Windows 11-style vertical scrollbar (up/down arrows + rounded thumb,
// no track fill) with pluggable LayoutManager, hit-testing, drag math, and Vulkan rendering.
struct UiScrollbar {
    UiScrollbar();
    ~UiScrollbar() = default;
    UiScrollbar(const UiScrollbar&) = delete;
    UiScrollbar& operator=(const UiScrollbar&) = delete;
    UiScrollbar(UiScrollbar&&) = delete;
    UiScrollbar& operator=(UiScrollbar&&) = delete;

    // Input scroll metrics consumed by the active LayoutManager.
    double scrollY = 0.0;
    double maxScrollY = 0.0;
    double viewportH = 1.0;

    // Computed interactive sub-part rects.
    UiRect up;
    UiRect down;
    UiRect track;
    UiRect thumb;

    bool valid() const { return track.valid() && thumb.valid(); }
    void clear();

    void setLayoutManager(std::unique_ptr<LayoutManager> lm);
    LayoutManager* getLayoutManager() const { return layoutManager_.get(); }

    void setScrollMetrics(double curScrollY, double curMaxScrollY, double curViewportH);
    void layout(const LayoutContext& ctx);

    // Convenience helper: updates scroll metrics and runs the active LayoutManager.
    void compute(const UiRect& container, float dpiScale,
                 double curScrollY, double curMaxScrollY, double curViewportH);

    UiScrollbarPart hitTest(float px, float py) const;

    // Converts a desired thumb top coordinate into a clamped scroll offset in [0, maxScrollY].
    double scrollForThumbTop(float desiredThumbY0, double curMaxScrollY) const;

    // Starts a mouse drag on the track/thumb. Sets outDragOffsetY, and returns true with
    // outJumpScrollY populated if the user clicked the track outside the thumb.
    bool beginDrag(float mouseY, double curMaxScrollY, float& outDragOffsetY, double& outJumpScrollY) const;

    void draw(UiMeshBuilder& mb, UiFontAtlas& font, const Theme& theme,
              float dpiScale, bool dragging, UiScrollbarPart hoveredPart) const;

private:
    std::unique_ptr<LayoutManager> layoutManager_;
};
