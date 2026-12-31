#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_icons.hpp"
#include "ui/ui_primitives.hpp"

#include <string>
#include <vector>

// Generic horizontal command toolbar control (icon + label + optional dropdown chevron,
// vertical group separators, and right-aligned trailing buttons) plus icon-button drawing.
struct UiToolbarButtonSpec {
    int actionId = 0;
    std::string label;
    UiIcon icon = UiIcon::None;
    bool active = false;
    bool enabled = true;
    bool hasChevron = false;
    bool alignRight = false;
    bool isSeparator = false;
};

struct UiToolbarButton {
    int actionId = 0;
    std::string label;
    UiIcon icon = UiIcon::None;
    UiRect rect;
    bool active = false;
    bool enabled = true;
    bool hasChevron = false;
};

class UiToolbar;

class ToolbarLayout final : public ExplicitLayout {
public:
    explicit ToolbarLayout(UiToolbar& toolbar) : toolbar_(toolbar) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiToolbar& toolbar_;
};

class UiToolbar : public UiControl {
public:
    UiToolbar();
    ~UiToolbar() override = default;

    std::vector<UiToolbarButtonSpec> specs;
    std::vector<UiToolbarButton> buttons;
    std::vector<float> separatorsX;
    int hoveredIndex = -1;

    int hitTestButton(float px, float py) const;
    UiRect buttonRectForAction(int actionId) const;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;
};

void drawUiIconButton(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiRect& rect,
        bool enabled,
        bool hovered,
        UiIcon icon);
