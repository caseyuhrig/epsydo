#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

// Unified DPI-scaled favorite star badge metrics shared by both Thumbnail View and Image View.
inline float favoriteStarSizePx(const float dpiScale) {
    return dip(32.0f, dpiScale);
}

inline float favoriteStarMarginPx(const float dpiScale) {
    return dip(7.0f, dpiScale);
}

inline void drawFavoriteStarBadge(
        UiMeshBuilder& mb,
        const float rightX,
        const float topY,
        const float dpiScale,
        const float minContainerExtentPx = 0.0f) {
    float starSize = favoriteStarSizePx(dpiScale);
    if (minContainerExtentPx > 0.0f) {
        starSize = std::min(starSize, std::max(dip(18.0f, dpiScale), minContainerExtentPx * 0.42f));
    }
    const float margin = favoriteStarMarginPx(dpiScale);
    const float x1 = rightX - margin;
    const float x0 = x1 - starSize;
    const float y0 = topY + margin;
    const float y1 = y0 + starSize;
    mb.star(x0, y0, x1, y1);
}

// Screen-space thumbnail grid tile overlays (auto-contrast filename captions,
// video TV episode title/subtitle overlays, and multi-select checkmark badges).
struct ExplorerTileCaption {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    std::string label;
    bool bottomIsLight = false;
};

struct ExplorerTileTvOverlay {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    std::string title;
    std::string subtitleLong;
    std::string subtitleShort;
    bool hasCornerPoster = false;
    bool isSelectedMulti = false;
    bool isStarred = false;
};

void drawExplorerTileOverlays(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiRect& gridRect,
        bool captionsVisible,
        size_t selectedCount,
        const std::vector<ExplorerTileCaption>& visibleCaptions,
        const std::vector<ExplorerTileTvOverlay>& visibleTvOverlays,
        const std::vector<UiRect>& visibleSelectedTiles);
