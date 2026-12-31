#include "ui/ui_tree_view.hpp"

#include <algorithm>
#include <cmath>

UiTreeHit hitTestUiTreeView(
        const UiRect& paneRect,
        const float dpiScale,
        const float rowHeight,
        const float scrollY,
        const std::vector<UiTreeRow>& rows,
        const float px, const float py) {
    if (!paneRect.valid() || !paneRect.contains(px, py) || rowHeight <= 1.0f) return {};
    const float relY = (py - paneRect.y0 - dip(6.0f, dpiScale)) + scrollY;
    if (relY < 0.0f) return {};
    const int rowIdx = static_cast<int>(std::floor(relY / rowHeight));
    if (rowIdx < 0 || static_cast<size_t>(rowIdx) >= rows.size()) return {};

    const UiTreeRow& row = rows[static_cast<size_t>(rowIdx)];
    const float indent = dip(10.0f + static_cast<float>(row.depth) * 14.0f, dpiScale);
    const float chevX1 = paneRect.x0 + indent + dip(18.0f, dpiScale);
    if (row.hasChildren && px >= paneRect.x0 + indent - dip(4.0f, dpiScale) && px <= chevX1) {
        return {UiTreeHit::Kind::ToggleExpand, rowIdx, row.nodeId};
    }
    return {UiTreeHit::Kind::Activate, rowIdx, row.nodeId};
}

void drawUiTreeView(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiRect& paneRect,
        const float rowHeight,
        const float scrollY,
        const std::vector<UiTreeRow>& rows,
        const int hoveredRowIndex,
        const UiScrollbar& scrollbar,
        const bool scrollbarDragging,
        const UiScrollbarPart hoveredSbPart) {
    if (!paneRect.valid()) return;
    const float s = dpiScale;
    const float stroke1 = std::max(1.0f, std::round(1.1f * s));
    const float padTop = dip(6.0f, s);
    const float rowPadX = dip(6.0f, s);
    const float rowRight = scrollbar.track.valid()
            ? (scrollbar.track.x0 - dip(4.0f, s))
            : (paneRect.x1 - dip(6.0f, s));
    const float navIconSz = dip(16.0f, s);
    const UiRect navClip{paneRect.x0, paneRect.y0, rowRight, paneRect.y1};

    for (size_t i = 0; i < rows.size(); i++) {
        const UiTreeRow& row = rows[i];
        const float y0 = paneRect.y0 + padTop + static_cast<float>(i) * rowHeight - scrollY;
        const float y1 = y0 + rowHeight;
        if (y1 <= paneRect.y0 || y0 >= paneRect.y1) continue;

        const UiRect rowRect{
            paneRect.x0 + rowPadX,
            std::max(y0, paneRect.y0),
            rowRight,
            std::min(y1, paneRect.y1)
        };
        if (!rowRect.valid()) continue;

        if (row.selected) {
            mb.rect(rowRect, theme.itemSelected, dip(4.0f, s));
        } else if (hoveredRowIndex == static_cast<int>(i)) {
            mb.rect(rowRect, theme.itemHover, dip(4.0f, s));
        }

        const float cy = (y0 + y1) * 0.5f;
        const float indent = dip(10.0f + static_cast<float>(row.depth) * 14.0f, s);
        const float chevCx = paneRect.x0 + indent + dip(6.0f, s);
        if (row.hasChildren) {
            if (font.hasIconFont()) {
                mb.iconGlyph(font, row.expanded ? 0xE70D : 0xE76C, dip(9.5f, s), chevCx, cy, theme.iconMuted, &navClip);
            } else if (cy >= paneRect.y0 + dip(4.0f, s) && cy <= paneRect.y1 - dip(4.0f, s) &&
                       chevCx + dip(4.0f, s) <= rowRight) {
                if (row.expanded) {
                    mb.drawChevronDown(chevCx, cy, dip(3.5f, s), stroke1, theme.iconMuted);
                } else {
                    mb.drawChevronRight(chevCx, cy, dip(3.5f, s), stroke1, theme.iconMuted);
                }
            }
        }

        float contentX = paneRect.x0 + indent + dip(18.0f, s);
        if (row.iconLayer >= 0 && cy - navIconSz * 0.5f >= paneRect.y0 && cy + navIconSz * 0.5f <= paneRect.y1 &&
            contentX + navIconSz <= rowRight) {
            mb.iconQuad(contentX, cy - navIconSz * 0.5f, contentX + navIconSz, cy + navIconSz * 0.5f, row.iconLayer);
        }
        contentX += navIconSz + dip(8.0f, s);

        const float pinReserve = row.isPinned ? dip(20.0f, s) : dip(6.0f, s);
        const float textMaxW = std::max(0.0f, rowRight - contentX - pinReserve);
        const std::string label = font.truncateToWidth(row.label, UiFontSize::Regular, textMaxW);
        mb.text(font, label, UiFontSize::Regular, contentX, y0, rowHeight, true,
                theme.textPrimary, &navClip);

        if (row.isPinned) {
            if (font.hasIconFont()) {
                mb.iconGlyph(font, 0xE718, dip(11.0f, s), rowRight - dip(10.0f, s), cy, theme.iconMuted, &navClip);
            } else if (cy >= paneRect.y0 + dip(5.0f, s) && cy <= paneRect.y1 - dip(5.0f, s)) {
                mb.drawPin(rowRight - dip(10.0f, s), cy, dip(4.4f, s), stroke1, theme.iconMuted);
            }
        }
    }

    scrollbar.draw(mb, font, theme, s, scrollbarDragging, hoveredSbPart);
}
