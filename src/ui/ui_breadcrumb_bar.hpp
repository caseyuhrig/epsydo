#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <string>
#include <vector>

// Generic clickable breadcrumb path bar control (with right-aligned overflow "..."
// and chevron separators) usable in File Explorer, Settings, Archive viewers, etc.
struct UiBreadcrumbSegment {
    std::string label;
};

std::vector<UiRect> computeUiBreadcrumbRects(
        const UiRect& pillRect,
        float dpiScale,
        const std::vector<std::string>& labels,
        UiFontAtlas& font);

int hitTestUiBreadcrumbs(
        const std::vector<UiRect>& segmentRects,
        float px, float py);

void drawUiBreadcrumbBar(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiRect& pillRect,
        const std::vector<std::string>& labels,
        const std::vector<UiRect>& segmentRects,
        int hoveredSegmentIndex);
