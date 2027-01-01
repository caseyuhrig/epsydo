#include "ui/ui_address_bar.hpp"

#include <algorithm>
#include <memory>

void AddressBarLayout::computeExplicit(const LayoutContext& ctx) {
    bar_.btnBack = {};
    bar_.btnForward = {};
    bar_.btnUp = {};
    bar_.btnRefresh = {};
    if (!ctx.bounds.valid()) {
        LayoutContext empty = ctx;
        empty.bounds = {};
        if (bar_.searchBox != nullptr) {
            bar_.searchBox->setVisible(false);
            bar_.searchBox->layout(empty);
        }
        if (bar_.breadcrumbBar != nullptr) {
            bar_.breadcrumbBar->layout(empty);
        }
        return;
    }

    const UiRect& r = ctx.bounds;
    const float s = ctx.dpiScale;
    const float navBtnSz = dip(34.0f, s);
    const float navBtnGap = dip(2.0f, s);
    const float addrCy = (r.y0 + r.y1) * 0.5f;
    float ax = r.x0 + dip(8.0f, s);
    auto nextNavBtn = [&]() -> UiRect {
        const UiRect br{ax, addrCy - navBtnSz * 0.5f, ax + navBtnSz, addrCy + navBtnSz * 0.5f};
        ax = br.x1 + navBtnGap;
        return br;
    };
    bar_.btnBack = nextNavBtn();
    bar_.btnForward = nextNavBtn();
    bar_.btnUp = nextNavBtn();
    bar_.btnRefresh = nextNavBtn();

    const float pillH = dip(30.0f, s);
    const float pillPad = dip(10.0f, s);
    const bool showSearch = (r.width() >= dip(580.0f, s));
    const float searchW = showSearch
            ? std::clamp(r.width() * 0.22f, dip(170.0f, s), dip(260.0f, s))
            : 0.0f;

    if (bar_.searchBox != nullptr) {
        bar_.searchBox->setVisible(showSearch);
        LayoutContext sctx = ctx;
        sctx.bounds = showSearch
                ? UiRect{r.x1 - pillPad - searchW, addrCy - pillH * 0.5f, r.x1 - pillPad, addrCy + pillH * 0.5f}
                : UiRect{};
        bar_.searchBox->layout(sctx);
    }

    if (bar_.breadcrumbBar != nullptr) {
        const float rightEdge = (showSearch && bar_.searchBox != nullptr)
                ? (bar_.searchBox->bounds().x0 - dip(8.0f, s))
                : (r.x1 - pillPad);
        LayoutContext bctx = ctx;
        bctx.bounds = {
            ax + dip(6.0f, s), addrCy - pillH * 0.5f,
            std::max(ax + dip(60.0f, s), rightEdge), addrCy + pillH * 0.5f
        };
        bar_.breadcrumbBar->layout(bctx);
    }
}

UiAddressBar::UiAddressBar() {
    setSizeHint({0.0f, 44.0f});
    breadcrumbBar = emplaceChild<UiBreadcrumbBar>();
    searchBox = emplaceChild<UiSearchBox>();
    setLayoutManager(std::make_unique<AddressBarLayout>(*this));
}

UiAddressBarPart UiAddressBar::hitTestNavButton(const float px, const float py) const {
    if (!visible() || !bounds().valid()) return UiAddressBarPart::None;
    if (btnBack.valid() && btnBack.contains(px, py)) return UiAddressBarPart::Back;
    if (btnForward.valid() && btnForward.contains(px, py)) return UiAddressBarPart::Forward;
    if (btnUp.valid() && btnUp.contains(px, py)) return UiAddressBarPart::Up;
    if (btnRefresh.valid() && btnRefresh.contains(px, py)) return UiAddressBarPart::Refresh;
    return UiAddressBarPart::None;
}

bool UiAddressBar::isNavButtonEnabled(const UiAddressBarPart part) const {
    switch (part) {
        case UiAddressBarPart::Back: return canGoBack;
        case UiAddressBarPart::Forward: return canGoForward;
        case UiAddressBarPart::Up: return canGoUp;
        case UiAddressBarPart::Refresh: return true;
        default: return false;
    }
}

platform::CursorShape UiAddressBar::cursorShape() const {
    return (hoveredButton != UiAddressBarPart::None && isNavButtonEnabled(hoveredButton))
            ? platform::CursorShape::Hand
            : platform::CursorShape::Arrow;
}

bool UiAddressBar::onMouseMove(const float x, const float y) {
    const UiAddressBarPart part = hitTestNavButton(x, y);
    if (part != hoveredButton) {
        hoveredButton = part;
        markDirty();
    }
    return part != UiAddressBarPart::None;
}

bool UiAddressBar::onMouseDown(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft) return false;
    const UiAddressBarPart part = hitTestNavButton(x, y);
    if (part == UiAddressBarPart::None || !isNavButtonEnabled(part)) return false;
    pressedButton_ = part;
    markDirty();
    return true;
}

bool UiAddressBar::onMouseUp(const float x, const float y, const int button, const int) {
    if (button != ui_input::kMouseLeft || pressedButton_ == UiAddressBarPart::None) return false;
    const UiAddressBarPart armed = pressedButton_;
    pressedButton_ = UiAddressBarPart::None;
    markDirty();
    if (hitTestNavButton(x, y) == armed && isNavButtonEnabled(armed) && onNavButtonClicked) {
        onNavButtonClicked(armed);
    }
    return true;
}

void UiAddressBar::onMouseLeave() {
    if (hoveredButton != UiAddressBarPart::None || pressedButton_ != UiAddressBarPart::None) {
        hoveredButton = UiAddressBarPart::None;
        pressedButton_ = UiAddressBarPart::None;
        markDirty();
    }
}

UiAddressBarHit UiAddressBar::hitTestPart(const float px, const float py) const {
    if (!visible() || !bounds().valid() || !bounds().contains(px, py)) return {};
    if (btnBack.valid() && btnBack.contains(px, py)) return {UiAddressBarPart::Back, -1};
    if (btnForward.valid() && btnForward.contains(px, py)) return {UiAddressBarPart::Forward, -1};
    if (btnUp.valid() && btnUp.contains(px, py)) return {UiAddressBarPart::Up, -1};
    if (btnRefresh.valid() && btnRefresh.contains(px, py)) return {UiAddressBarPart::Refresh, -1};
    if (breadcrumbBar != nullptr) {
        if (const int idx = breadcrumbBar->hitTestSegment(px, py); idx >= 0) {
            return {UiAddressBarPart::Breadcrumb, idx};
        }
    }
    if (searchBox != nullptr) {
        if (const UiSearchBoxPart sp = searchBox->hitTestPart(px, py); sp != UiSearchBoxPart::None) {
            return {sp == UiSearchBoxPart::Clear ? UiAddressBarPart::SearchClear : UiAddressBarPart::SearchBox, -1};
        }
    }
    return {};
}

void UiAddressBar::renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) {
    if (!bounds().valid()) return;
    mb.rect(bounds(), ctx.theme.activeTabBg);
    mb.rect(bounds().x0, bounds().y1 - 1.0f, bounds().x1, bounds().y1, ctx.theme.separator);
    drawUiIconButton(mb, ctx.font, ctx.theme, ctx.dpiScale, btnBack, canGoBack,
            hoveredButton == UiAddressBarPart::Back, UiIcon::ArrowLeft);
    drawUiIconButton(mb, ctx.font, ctx.theme, ctx.dpiScale, btnForward, canGoForward,
            hoveredButton == UiAddressBarPart::Forward, UiIcon::ArrowRight);
    drawUiIconButton(mb, ctx.font, ctx.theme, ctx.dpiScale, btnUp, canGoUp,
            hoveredButton == UiAddressBarPart::Up, UiIcon::ArrowUp);
    drawUiIconButton(mb, ctx.font, ctx.theme, ctx.dpiScale, btnRefresh, true,
            hoveredButton == UiAddressBarPart::Refresh, UiIcon::Refresh);
}
