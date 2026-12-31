#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <string>

enum class UiStatusBarPart {
    None,
    Minus,
    Plus,
};

class UiStatusBar;

class StatusBarLayout final : public ExplicitLayout {
public:
    explicit StatusBarLayout(UiStatusBar& statusBar) : statusBar_(statusBar) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiStatusBar& statusBar_;
};

// Generic bottom status bar control (left/right status text + optional trailing "-" / "+" zoom buttons).
class UiStatusBar : public UiControl {
public:
    UiStatusBar();
    ~UiStatusBar() override = default;

    std::string leftText;
    std::string rightText;
    bool showZoomButtons = true;
    bool minusHovered = false;
    bool plusHovered = false;

    // Computed button rects.
    UiRect minusBtn;
    UiRect plusBtn;

    UiStatusBarPart hitTestPart(float px, float py) const;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;
};
