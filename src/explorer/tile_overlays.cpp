#include "explorer/tile_overlays.hpp"
#include "ui/ui_icons.hpp"

#include <algorithm>
#include <cmath>

namespace {

void drawTileFilenameCaptions(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const float s,
        const UiRect& gridRect,
        const std::vector<ExplorerTileCaption>& visibleCaptions) {
    const float padX = dip(6.0f, s);
    const float padBottom = dip(5.0f, s);
    const float capH = font.textHeight(UiFontSize::Small);
    for (const ExplorerTileCaption& cap : visibleCaptions) {
        const float tileW = cap.x1 - cap.x0;
        const float tileH = cap.y1 - cap.y0;
        if (tileW < dip(40.0f, s) || tileH < capH + padBottom * 2.0f) continue;

        const std::string truncated = font.truncateToWidth(cap.label, UiFontSize::Small, tileW - padX * 2.0f);
        if (truncated.empty()) continue;

        const UiTextBounds capBounds = font.measureText(truncated, UiFontSize::Small);
        const float tx = std::round(cap.x0 + (tileW - capBounds.width) * 0.5f);
        const float ty = std::round(cap.y1 - padBottom - capBounds.height);

        // Auto-contrast: white text + dark 1px shadow on dark bottoms; black text + light 1px shadow on light bottoms.
        const ThemeColor textCol = cap.bottomIsLight ? ThemeColor{14, 14, 16, 255} : ThemeColor{250, 250, 252, 255};
        const ThemeColor shadowCol = cap.bottomIsLight ? ThemeColor{255, 255, 255, 165} : ThemeColor{0, 0, 0, 190};

        mb.text(font, truncated, UiFontSize::Small, tx + 1.0f, ty + 1.0f, capBounds.height, false, shadowCol, &gridRect);
        mb.text(font, truncated, UiFontSize::Small, tx, ty, capBounds.height, false, textCol, &gridRect);
    }
}

void drawTileTvOverlays(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const float s,
        const UiRect& gridRect,
        const int thumbCellSize,
        const bool captionsVisible,
        const std::vector<ExplorerTileTvOverlay>& visibleTvOverlays) {
    const float padRight = dip(8.0f, s);
    const float padTop = dip(7.0f, s);
    const float titleLineGap = dip(2.0f, s);
    const float subGap = dip(4.0f, s);
    const float capHSmall = font.textHeight(UiFontSize::Small);
    const float bottomReserve = captionsVisible ? (capHSmall + dip(10.0f, s)) : dip(8.0f, s);
    const float starSize = std::clamp(static_cast<float>(thumbCellSize) * 0.14f, 18.0f, 30.0f);

    auto wrapTitleTwoLines = [&](const std::string& title, const UiFontSize sz,
                                 const float maxW, const bool allowTwoLines) -> std::vector<std::string> {
        if (font.measureText(title, sz).width <= maxW) {
            return {title};
        }
        if (allowTwoLines) {
            size_t bestSpace = std::string::npos;
            for (size_t i = 0; i < title.size(); i++) {
                if (title[i] == ' ' && i > 0 && i + 1 < title.size()) {
                    if (font.measureText(title.substr(0, i), sz).width <= maxW) {
                        bestSpace = i;
                    } else {
                        break;
                    }
                }
            }
            if (bestSpace != std::string::npos) {
                const std::string l1 = title.substr(0, bestSpace);
                const std::string l2 = font.truncateToWidth(title.substr(bestSpace + 1), sz, maxW);
                if (!l1.empty() && !l2.empty()) {
                    return {l1, l2};
                }
            }
        }
        const std::string single = font.truncateToWidth(title, sz, maxW);
        return single.empty() ? std::vector<std::string>{} : std::vector<std::string>{single};
    };

    for (const ExplorerTileTvOverlay& ov : visibleTvOverlays) {
        if (ov.title.empty()) continue;
        const float tileW = ov.x1 - ov.x0;
        const float tileH = ov.y1 - ov.y0;
        if (tileW < dip(96.0f, s) || tileH < dip(64.0f, s)) continue;

        // Avoid colliding with top-right multi-select badge or favorite star when present.
        float rightInset = padRight;
        if (ov.isSelectedMulti) {
            rightInset = std::max(rightInset, dip(7.0f, s) + dip(20.0f, s) + dip(6.0f, s));
        }
        if (ov.isStarred) {
            rightInset = std::max(rightInset, 6.0f + starSize + dip(5.0f, s));
        }

        // Avoid colliding with the top-left 2/3-height mini-poster on widescreen scene cards.
        float leftInset = dip(8.0f, s);
        if (ov.hasCornerPoster && tileW > tileH * 1.15f) {
            leftInset = std::max(leftInset, std::min(tileW * 0.42f, tileH * 0.56f));
        }

        const float rightEdge = ov.x1 - rightInset;
        const float leftEdge = ov.x0 + leftInset;
        const float maxTextW = rightEdge - leftEdge;
        if (maxTextW < dip(40.0f, s)) continue;

        const UiFontSize titleSize = (maxTextW >= dip(96.0f, s) && tileH >= dip(100.0f, s))
                ? UiFontSize::MediumBold
                : UiFontSize::RegularBold;
        const UiFontSize subSize = UiFontSize::Small;
        const UiTextBounds titleMetrics = font.measureText("Ag", titleSize);
        const UiTextBounds subMetrics = font.measureText("Ag", subSize);
        const float titleH = titleMetrics.height;
        const float titleStep = titleMetrics.lineHeight + titleLineGap;
        const float subH = subMetrics.height;

        std::string subText;
        if (!ov.subtitleLong.empty()) {
            if (font.measureText(ov.subtitleLong, subSize).width <= maxTextW) {
                subText = ov.subtitleLong;
            } else if (!ov.subtitleShort.empty() && font.measureText(ov.subtitleShort, subSize).width <= maxTextW) {
                subText = ov.subtitleShort;
            } else {
                const std::string& base = !ov.subtitleShort.empty() ? ov.subtitleShort : ov.subtitleLong;
                subText = font.truncateToWidth(base, subSize, maxTextW);
            }
        }

        const float maxAvailH = (ov.y1 - bottomReserve) - (ov.y0 + padTop);
        const bool allowTwoTitleLines = (tileH >= dip(115.0f, s));
        std::vector<std::string> titleLines = wrapTitleTwoLines(ov.title, titleSize, maxTextW, allowTwoTitleLines);
        if (titleLines.empty()) continue;

        auto computeBlockHeight = [&](const size_t numTitleLines) {
            float h = (numTitleLines > 1)
                    ? (static_cast<float>(numTitleLines - 1) * titleStep + titleH)
                    : titleH;
            if (!subText.empty()) h += subGap + subH;
            return h;
        };

        float blockH = computeBlockHeight(titleLines.size());
        if (blockH > maxAvailH && titleLines.size() > 1) {
            titleLines = wrapTitleTwoLines(ov.title, titleSize, maxTextW, false);
            if (titleLines.empty()) continue;
            blockH = computeBlockHeight(titleLines.size());
        }
        if (blockH > maxAvailH) continue;

        const float topY = std::round(ov.y0 + padTop);
        if (rightEdge <= gridRect.x0 || leftEdge >= gridRect.x1 ||
            topY + blockH <= gridRect.y0 || topY >= gridRect.y1) {
            continue;
        }

        const ThemeColor titleCol{252, 253, 255, 255};
        const ThemeColor titleShadowSoft{0, 0, 0, 150};
        const ThemeColor titleShadowCore{0, 0, 0, 230};
        const ThemeColor subCol{236, 240, 246, 250};
        const ThemeColor subShadow{0, 0, 0, 215};

        float curY = topY;
        for (size_t li = 0; li < titleLines.size(); li++) {
            const float lw = font.measureText(titleLines[li], titleSize).width;
            const float tx = std::round(rightEdge - lw);
            const float ty = std::round(curY);
            mb.text(font, titleLines[li], titleSize, tx + 1.0f, ty + 2.0f, titleH, false, titleShadowSoft, &gridRect);
            mb.text(font, titleLines[li], titleSize, tx + 1.0f, ty + 1.0f, titleH, false, titleShadowCore, &gridRect);
            mb.text(font, titleLines[li], titleSize, tx, ty, titleH, false, titleCol, &gridRect);
            curY += (li + 1 < titleLines.size()) ? titleStep : titleH;
        }

        if (!subText.empty()) {
            curY += subGap;
            const float subW = font.measureText(subText, subSize).width;
            const float sx = std::round(rightEdge - subW);
            const float sy = std::round(curY);
            mb.text(font, subText, subSize, sx + 1.0f, sy + 1.0f, subH, false, subShadow, &gridRect);
            mb.text(font, subText, subSize, sx, sy, subH, false, subCol, &gridRect);
        }
    }
}

void drawTileSelectionBadges(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float s,
        const UiRect& gridRect,
        const std::vector<UiRect>& visibleSelectedTiles) {
    const float side = dip(20.0f, s);
    const float inset = dip(7.0f, s);
    const ThemeColor fill = theme.accent;
    const bool lightFill = (fill.r * 299 + fill.g * 587 + fill.b * 114) / 1000 > 150;
    const ThemeColor checkCol = lightFill ? ThemeColor{14, 14, 16, 255} : ThemeColor{255, 255, 255, 255};
    for (const UiRect& tile : visibleSelectedTiles) {
        const UiRect badge{tile.x1 - inset - side, tile.y0 + inset, tile.x1 - inset, tile.y0 + inset + side};
        if (badge.x0 < tile.x0 || badge.y0 < gridRect.y0 || badge.y1 > gridRect.y1 || badge.x1 > gridRect.x1) {
            continue;
        }
        mb.softShadow(badge, 0.0f, dip(1.0f, s), side * 0.5f, dip(5.0f, s), {0, 0, 0, 130});
        mb.rect(badge, fill, side * 0.5f);
        mb.rect(badge, ThemeColor{255, 255, 255, 255}, side * 0.5f, std::max(1.0f, dip(1.5f, s)));
        drawUiIcon(mb, font, UiIcon::Check, dip(11.0f, s),
                (badge.x0 + badge.x1) * 0.5f, (badge.y0 + badge.y1) * 0.5f, checkCol, s);
    }
}

}  // namespace

void drawExplorerTileOverlays(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiRect& gridRect,
        const int thumbCellSize,
        const bool captionsVisible,
        const size_t selectedCount,
        const std::vector<ExplorerTileCaption>& visibleCaptions,
        const std::vector<ExplorerTileTvOverlay>& visibleTvOverlays,
        const std::vector<UiRect>& visibleSelectedTiles) {
    if (!gridRect.valid()) return;
    if (captionsVisible && !visibleCaptions.empty()) {
        drawTileFilenameCaptions(mb, font, dpiScale, gridRect, visibleCaptions);
    }
    if (!visibleTvOverlays.empty()) {
        drawTileTvOverlays(mb, font, dpiScale, gridRect, thumbCellSize, captionsVisible, visibleTvOverlays);
    }
    if (selectedCount > 1 && !visibleSelectedTiles.empty()) {
        drawTileSelectionBadges(mb, font, theme, dpiScale, gridRect, visibleSelectedTiles);
    }
}
