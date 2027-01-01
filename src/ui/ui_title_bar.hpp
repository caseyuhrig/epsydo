#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_primitives.hpp"

#include <functional>
#include <string>

enum class UiTitleBarPart {
    None,
    DragArea,
    Minimize,
    Maximize,
    Close,
};

class UiTitleBar;

class TitleBarLayout final : public ExplicitLayout {
public:
    explicit TitleBarLayout(UiTitleBar& titleBar) : titleBar_(titleBar) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiTitleBar& titleBar_;
};

// Reusable themed window title bar control (optional shell icon, window title,
// focused/unfocused surface tint, caption drag region, and Min / Max / Close buttons).
class UiTitleBar : public UiControl {
public:
    UiTitleBar();
    ~UiTitleBar() override = default;

    std::string title;
    int iconLayer = -1;
    bool windowFocused = true;
    bool maximized = false;
    bool showMinimize = true;
    bool showMaximize = true;
    bool drawBottomSeparator = true;

    UiRect btnMinimize;
    UiRect btnMaximize;
    UiRect btnClose;

    std::function<void()> onMinimizeClicked;
    std::function<void()> onMaximizeClicked;
    std::function<void()> onCloseClicked;

    UiTitleBarPart hitTestPart(float px, float py) const;
    bool isCaptionDragAt(const float px, const float py) const {
        return hitTestPart(px, py) == UiTitleBarPart::DragArea;
    }

    platform::CursorShape cursorShape() const override;
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    void onMouseLeave() override;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    UiTitleBarPart hoveredPart_ = UiTitleBarPart::None;
    UiTitleBarPart pressedPart_ = UiTitleBarPart::None;
};
