#include "ui/ui_breadcrumb_bar.hpp"
#include "core/file_utils.hpp"

#include <algorithm>
#include <cmath>

void UiFilePathBreadcrumbModel::setPath(const std::filesystem::path& dirPath) {
    segments_.clear();
    if (dirPath.empty()) return;
    std::filesystem::path acc;
    for (const std::filesystem::path& part : dirPath) {
        const std::string s = file_utils::utf8FromPath(part);
        if (s.empty() || s == "\\" || s == "/") {
            acc /= part;
            continue;
        }
        acc /= part;
        std::filesystem::path target = acc;
        // Ensure Windows drive roots keep their trailing separator ("C:\") for directory validity.
        if (s.size() == 2 && s[1] == ':') {
            target = std::filesystem::path(s + "\\");
            acc = target;
        }
        segments_.push_back({s, std::move(target)});
    }
}

std::vector<UiRect> computeUiBreadcrumbRects(
        const UiRect& pillRect,
        const float dpiScale,
        const IUiBreadcrumbModel& model,
        UiFontAtlas& font) {
    const size_t count = model.segmentCount();
    std::vector<UiRect> rects(count);
    if (count == 0 || !pillRect.valid()) return rects;

    const float s = dpiScale;
    const float segPadX = dip(7.0f, s);
    const float chevW = dip(14.0f, s);
    const float ellipsisW = dip(24.0f, s);
    const float leftPad = dip(10.0f, s);
    const float rightPad = dip(6.0f, s);
    const float pillRightLimit = pillRect.x1 - rightPad;
    const float maxW = std::max(0.0f, pillRightLimit - (pillRect.x0 + leftPad));

    std::vector<float> segWidths(count, 0.0f);
    float totalAllW = 0.0f;
    for (size_t i = 0; i < count; i++) {
        segWidths[i] = font.measureText(model.segmentLabel(i), UiFontSize::Regular).width + segPadX * 2.0f;
        totalAllW += segWidths[i] + (i > 0 ? chevW : 0.0f);
    }

    size_t firstVisible = 0;
    if (totalAllW > maxW) {
        const float fitBudget = std::max(0.0f, maxW - ellipsisW);
        firstVisible = count;
        float usedW = 0.0f;
        for (size_t i = count; i > 0; i--) {
            const float needed = segWidths[i - 1] + (firstVisible < count ? chevW : 0.0f);
            if (usedW + needed > fitBudget && firstVisible < count) {
                break;
            }
            usedW += needed;
            firstVisible = i - 1;
        }
    }

    float bx = pillRect.x0 + leftPad;
    if (firstVisible > 0) {
        bx += ellipsisW;
    }
    for (size_t i = firstVisible; i < count; i++) {
        const float avail = pillRightLimit - bx;
        if (avail <= dip(8.0f, s)) break;
        const float w = std::min(segWidths[i], avail);
        rects[i] = {bx, pillRect.y0 + dip(2.0f, s), bx + w, pillRect.y1 - dip(2.0f, s)};
        bx += w + chevW;
        if (bx >= pillRightLimit) break;
    }
    return rects;
}

int hitTestUiBreadcrumbs(
        const std::vector<UiRect>& segmentRects,
        const float px, const float py) {
    for (size_t i = 0; i < segmentRects.size(); i++) {
        if (segmentRects[i].valid() && segmentRects[i].contains(px, py)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void drawUiBreadcrumbBar(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        const float dpiScale,
        const UiRect& pillRect,
        const IUiBreadcrumbModel& model,
        const std::vector<UiRect>& segmentRects,
        const int hoveredSegmentIndex) {
    if (!pillRect.valid()) return;
    const float s = dpiScale;
    const float stroke1 = std::max(1.0f, std::round(1.1f * s));
    const float pillRad = dip(5.0f, s);

    mb.rect(pillRect, theme.addressPillBg, pillRad);
    mb.rect(pillRect, theme.addressPillBorder, pillRad, 1.0f);

    const size_t count = model.segmentCount();
    bool drewLeadingEllipsis = false;
    for (size_t i = 0; i < count && i < segmentRects.size(); i++) {
        const UiRect& seg = segmentRects[i];
        if (!seg.valid()) {
            if (i == 0 && !drewLeadingEllipsis) {
                drewLeadingEllipsis = true;
                mb.text(font, "...", UiFontSize::Regular,
                        pillRect.x0 + dip(10.0f, s), pillRect.y0, pillRect.height(),
                        true, theme.textSecondary, &pillRect);
            }
            continue;
        }
        if (hoveredSegmentIndex == static_cast<int>(i)) {
            mb.rect(seg, theme.itemHover, dip(4.0f, s));
        }
        const bool isLast = (i + 1 == count);
        const std::string txt = font.truncateToWidth(
                model.segmentLabel(i), UiFontSize::Regular, std::max(0.0f, seg.width() - dip(8.0f, s)));
        mb.text(font, txt, UiFontSize::Regular,
                seg.x0 + dip(6.0f, s), seg.y0, seg.height(), true,
                isLast ? theme.textPrimary : theme.textSecondary, &seg);
        if (!isLast && i + 1 < segmentRects.size() && segmentRects[i + 1].valid()) {
            const float chevCx = seg.x1 + dip(7.0f, s);
            if (chevCx + dip(4.0f, s) <= pillRect.x1 - dip(4.0f, s)) {
                if (font.hasIconFont()) {
                    mb.iconGlyph(font, 0xE76C, dip(9.5f, s), chevCx,
                            (seg.y0 + seg.y1) * 0.5f, theme.iconMuted, &pillRect);
                } else {
                    mb.drawChevronRight(chevCx, (seg.y0 + seg.y1) * 0.5f,
                            dip(3.4f, s), stroke1, theme.iconMuted);
                }
            }
        }
    }
}
