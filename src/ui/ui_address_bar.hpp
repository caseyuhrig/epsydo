#pragma once

#include "ui/layout_manager.hpp"
#include "ui/ui_breadcrumb_bar.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_search_box.hpp"
#include "ui/ui_toolbar.hpp"

#include <functional>

enum class UiAddressBarPart {
    None,
    Back,
    Forward,
    Up,
    Refresh,
    Breadcrumb,
    SearchBox,
    SearchClear,
};

struct UiAddressBarHit {
    UiAddressBarPart part = UiAddressBarPart::None;
    int breadcrumbIndex = -1;
};

class UiAddressBar;

class AddressBarLayout final : public ExplicitLayout {
public:
    explicit AddressBarLayout(UiAddressBar& bar) : bar_(bar) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiAddressBar& bar_;
};

// Generic navigation address bar control composing Back/Forward/Up/Refresh icon buttons,
// a clickable UiBreadcrumbBar, and a responsive UiSearchBox pill.
class UiAddressBar : public UiControl {
public:
    UiAddressBar();
    ~UiAddressBar() override = default;

    bool canGoBack = false;
    bool canGoForward = false;
    bool canGoUp = false;
    UiAddressBarPart hoveredButton = UiAddressBarPart::None;

    // Computed icon button rects.
    UiRect btnBack;
    UiRect btnForward;
    UiRect btnUp;
    UiRect btnRefresh;

    // Child controls owned by UiAddressBar.
    UiBreadcrumbBar* breadcrumbBar = nullptr;
    UiSearchBox* searchBox = nullptr;

    std::function<void(UiAddressBarPart button)> onNavButtonClicked;

    UiAddressBarHit hitTestPart(float px, float py) const;
    platform::CursorShape cursorShape() const override;
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    void onMouseLeave() override;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    UiAddressBarPart hitTestNavButton(float px, float py) const;
    bool isNavButtonEnabled(UiAddressBarPart part) const;
    UiAddressBarPart pressedButton_ = UiAddressBarPart::None;
};
