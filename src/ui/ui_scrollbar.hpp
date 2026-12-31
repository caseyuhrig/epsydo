#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

enum class UiScrollbarPart {
    None,
    Up,
    Down,
    Track,
};

// Reusable slim Windows 11-style vertical scrollbar (up/down arrows + rounded thumb,
// no track fill) with layout, hit-testing, drag math, and Vulkan rendering.
struct UiScrollbar {
    UiRect up;
    UiRect down;
    UiRect track;
    UiRect thumb;

    bool valid() const { return track.valid() && thumb.valid(); }
    void clear();

    void compute(const UiRect& container, float dpiScale,
                 double scrollY, double maxScrollY, double viewportH);

    UiScrollbarPart hitTest(float px, float py) const;

    // Converts a desired thumb top coordinate into a clamped scroll offset in [0, maxScrollY].
    double scrollForThumbTop(float desiredThumbY0, double maxScrollY) const;

    // Starts a mouse drag on the track/thumb. Sets outDragOffsetY, and returns true with
    // outJumpScrollY populated if the user clicked the track outside the thumb.
    bool beginDrag(float mouseY, double maxScrollY, float& outDragOffsetY, double& outJumpScrollY) const;

    void draw(UiMeshBuilder& mb, UiFontAtlas& font, const Theme& theme,
              float dpiScale, bool dragging, UiScrollbarPart hoveredPart) const;
};
