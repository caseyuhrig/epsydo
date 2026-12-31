#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstddef>
#include <string>
#include <vector>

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
        int thumbCellSize,
        bool captionsVisible,
        size_t selectedCount,
        const std::vector<ExplorerTileCaption>& visibleCaptions,
        const std::vector<ExplorerTileTvOverlay>& visibleTvOverlays,
        const std::vector<UiRect>& visibleSelectedTiles);
