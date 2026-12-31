#pragma once

#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstddef>
#include <string>
#include <vector>

// Data model interface for the generic tabbed title bar control (tabs with close buttons,
// "+" new-tab button, drag-reorder preview, and standard window caption buttons).
class IUiTabModel {
public:
    virtual ~IUiTabModel() = default;
    virtual size_t tabCount() const = 0;
    virtual const std::string& tabTitle(size_t index) const = 0;
    virtual int tabIconLayer(size_t index) const = 0;
    virtual bool tabActive(size_t index) const = 0;
};

struct UiTabItem {
    std::string title;
    int iconLayer = -1;
    bool active = false;
};

class UiTabListModel final : public IUiTabModel {
public:
    std::vector<UiTabItem> items;

    size_t tabCount() const override { return items.size(); }
    const std::string& tabTitle(const size_t index) const override { return items[index].title; }
    int tabIconLayer(const size_t index) const override { return items[index].iconLayer; }
    bool tabActive(const size_t index) const override { return items[index].active; }
};

struct UiTabBarLayout {
    std::vector<UiRect> tabRects;
    std::vector<UiRect> tabCloseRects;
    UiRect newTabRect;
    UiRect btnMinimize;
    UiRect btnMaximize;
    UiRect btnClose;
};

struct UiTabBarVisualState {
    bool maximized = false;
    int hoveredTabIndex = -1;
    int hoveredCloseTabIndex = -1;
    bool newTabHovered = false;
    bool minHovered = false;
    bool minPressed = false;
    bool maxHovered = false;
    bool maxPressed = false;
    bool closeHovered = false;
    bool closePressed = false;
    int draggingTabIndex = -1;
    float draggingTabOffsetX = 0.0f;
};

UiTabBarLayout computeUiTabBarLayout(
        const UiRect& titleBar,
        float dpiScale,
        const IUiTabModel& model);

void drawUiTabBar(
        UiMeshBuilder& mb,
        UiFontAtlas& font,
        const Theme& theme,
        float dpiScale,
        const UiTabBarLayout& layout,
        const IUiTabModel& model,
        const UiTabBarVisualState& state);
