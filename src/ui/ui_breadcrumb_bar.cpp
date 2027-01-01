#include "ui/ui_breadcrumb_bar.hpp"
#include "core/file_utils.hpp"
#include "ui/ui_icons.hpp"

#include <algorithm>
#include <cmath>
#include <memory>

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

void BreadcrumbBarLayout::computeExplicit(const LayoutContext& ctx) {
    bar_.segmentRects.clear();
    if (bar_.model == nullptr || ctx.font == nullptr || !ctx.bounds.valid()) return;

    const IUiBreadcrumbModel& model = *bar_.model;
    const size_t count = model.segmentCount();
    bar_.segmentRects.resize(count);
    if (count == 0) return;

    const UiRect& pillRect = ctx.bounds;
    const float s = ctx.dpiScale;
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
        segWidths[i] = ctx.font->measureText(model.segmentLabel(i), UiFontSize::Regular).width + segPadX * 2.0f;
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
        bar_.segmentRects[i] = {bx, pillRect.y0 + dip(2.0f, s), bx + w, pillRect.y1 - dip(2.0f, s)};
        bx += w + chevW;
        if (bx >= pillRightLimit) break;
    }
}

UiBreadcrumbBar::UiBreadcrumbBar() {
    setLayoutManager(std::make_unique<BreadcrumbBarLayout>(*this));
}

int UiBreadcrumbBar::hitTestSegment(const float px, const float py) const {
    if (!visible() || !bounds().valid()) return -1;
    for (size_t i = 0; i < segmentRects.size(); i++) {
        if (segmentRects[i].valid() && segmentRects[i].contains(px, py)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

platform::CursorShape UiBreadcrumbBar::cursorShape() const {
    return (hoveredSegmentIndex >= 0) ? platform::CursorShape::Hand : platform::CursorShape::Arrow;
}

bool UiBreadcrumbBar::onMouseMove(const float x, const float y) {
    const int idx = hitTestSegment(x, y);
    if (idx != hoveredSegmentIndex) {
        hoveredSegmentIndex = idx;
        markDirty();
    }
    return idx >= 0;
}

bool UiBreadcrumbBar::onMouseDown(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft && button != ui_input::kMouseMiddle) return false;
    const int idx = hitTestSegment(x, y);
    if (idx < 0) return false;
    pressedSegment_ = idx;
    pressedMiddle_ = (button == ui_input::kMouseMiddle);
    markDirty();
    return true;
}

bool UiBreadcrumbBar::onMouseUp(const float x, const float y, const int button, const int) {
    const bool middle = (button == ui_input::kMouseMiddle);
    if ((button != ui_input::kMouseLeft && !middle) || pressedSegment_ < 0 || middle != pressedMiddle_) return false;
    const int seg = pressedSegment_;
    pressedSegment_ = -1;
    pressedMiddle_ = false;
    markDirty();
    if (hitTestSegment(x, y) == seg && onSegmentClicked) {
        onSegmentClicked(seg, middle);
    }
    return true;
}

void UiBreadcrumbBar::onMouseLeave() {
    if (hoveredSegmentIndex != -1 || pressedSegment_ != -1) {
        hoveredSegmentIndex = -1;
        pressedSegment_ = -1;
        pressedMiddle_ = false;
        markDirty();
    }
}

void UiBreadcrumbBar::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    const UiRect& pillRect = bounds();
    if (!pillRect.valid()) return;
    const float s = ctx.dpiScale;
    const float pillRad = dip(5.0f, s);

    mb.rect(pillRect, ctx.theme.addressPillBg, pillRad);
    mb.rect(pillRect, ctx.theme.addressPillBorder, pillRad, 1.0f);

    if (model == nullptr) return;
    const size_t count = model->segmentCount();
    bool drewLeadingEllipsis = false;
    for (size_t i = 0; i < count && i < segmentRects.size(); i++) {
        const UiRect& seg = segmentRects[i];
        if (!seg.valid()) {
            if (i == 0 && !drewLeadingEllipsis) {
                drewLeadingEllipsis = true;
                mb.text(ctx.font, "...", UiFontSize::Regular,
                        pillRect.x0 + dip(10.0f, s), pillRect.y0, pillRect.height(),
                        true, ctx.theme.textSecondary, &pillRect);
            }
            continue;
        }
        if (hoveredSegmentIndex == static_cast<int>(i)) {
            mb.rect(seg, ctx.theme.itemHover, dip(4.0f, s));
        }
        const bool isLast = (i + 1 == count);
        const std::string txt = ctx.font.truncateToWidth(
                model->segmentLabel(i), UiFontSize::Regular, std::max(0.0f, seg.width() - dip(8.0f, s)));
        mb.text(ctx.font, txt, UiFontSize::Regular,
                seg.x0 + dip(6.0f, s), seg.y0, seg.height(), true,
                isLast ? ctx.theme.textPrimary : ctx.theme.textSecondary, &seg);
        if (!isLast && i + 1 < segmentRects.size() && segmentRects[i + 1].valid()) {
            const float chevCx = seg.x1 + dip(7.0f, s);
            if (chevCx + dip(4.0f, s) <= pillRect.x1 - dip(4.0f, s)) {
                drawUiIcon(mb, ctx.font, UiIcon::ChevronRight, dip(9.5f, s), chevCx,
                        (seg.y0 + seg.y1) * 0.5f, ctx.theme.iconMuted, s, &pillRect);
            }
        }
    }
}
