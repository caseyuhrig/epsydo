#pragma once

#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstddef>
#include <functional>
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

struct UiTabBarVisualState {
    bool windowFocused = true;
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

struct UiTabBarHit {
    enum class Kind {
        None,
        Tab,
        TabClose,
        NewTab,
        Minimize,
        Maximize,
        Close,
        DragArea,
    };
    Kind kind = Kind::None;
    int tabIndex = -1;
};

class UiTabBar;

class TabBarLayout final : public ExplicitLayout {
public:
    explicit TabBarLayout(UiTabBar& tabBar) : tabBar_(tabBar) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    UiTabBar& tabBar_;
};

class UiTabBar : public UiControl {
public:
    UiTabBar();
    ~UiTabBar() override = default;

    const IUiTabModel* model = nullptr;
    UiTabBarVisualState visual;

    // Computed interactive sub-rects.
    std::vector<UiRect> tabRects;
    std::vector<UiRect> tabCloseRects;
    UiRect newTabRect;
    UiRect btnMinimize;
    UiRect btnMaximize;
    UiRect btnClose;

    std::function<void(int tabIndex, float x, float y)> onTabPressed;
    std::function<void(int tabIndex)> onTabMiddleClicked;
    std::function<void(int tabIndex)> onTabCloseClicked;
    std::function<void()> onNewTabClicked;
    std::function<void()> onMinimizeClicked;
    std::function<void()> onMaximizeClicked;
    std::function<void()> onCloseClicked;
    std::function<void(float x, float y)> onTabDragMove;
    std::function<void()> onTabDragEnd;

    void setTabDragActive(bool active);
    UiTabBarHit hitTestPart(float px, float py) const;
    platform::CursorShape cursorShape() const override;
    bool onMouseMove(float x, float y) override;
    bool onMouseDown(float x, float y, int button, int mods) override;
    bool onMouseUp(float x, float y, int button, int mods) override;
    void onMouseLeave() override;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;

private:
    void updateHoverFromHit(const UiTabBarHit& hit);

    UiTabBarHit pressedHit_{};
    bool pressedMiddle_ = false;
    bool tabDragCaptured_ = false;
};
