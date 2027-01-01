#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <functional>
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

    std::function<void()> onZoomOut;
    std::function<void()> onZoomIn;

    UiStatusBarPart hitTestPart(float px, float py) const;
    platform::CursorShape cursorShape() const override;
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    void onMouseLeave() override;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    UiStatusBarPart pressedPart_ = UiStatusBarPart::None;
};
