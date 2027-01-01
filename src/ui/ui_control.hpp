#pragma once

#include "platform/platform.hpp"
#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_input_types.hpp"
#include "ui/ui_primitives.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

class UiInputRouter;
class IUiWindowHost;

struct UiRenderContext {
    UiFontAtlas& font;
    const Theme& theme;
    float dpiScale = 1.0f;
};

// Size preferences (in DIP) read by container LayoutManagers (BoxLayout, DockLayout, SplitLayout).
struct UiSizeHint {
    float preferredW = 0.0f;
    float preferredH = 0.0f;
    float minW = 0.0f;
    float minH = 0.0f;
    float maxW = 1e9f;
    float maxH = 1e9f;
    float flex = 0.0f;  // > 0 shares remaining main-axis space proportionally in BoxLayout
};

// Base class for all interactive and container UI controls in src/ui/.
// Owns bounds, visibility, child hierarchy, and a pluggable LayoutManager.
class UiControl {
public:
    UiControl() = default;
    virtual ~UiControl() = default;
    UiControl(const UiControl&) = delete;
    UiControl& operator=(const UiControl&) = delete;
    UiControl(UiControl&&) = delete;
    UiControl& operator=(UiControl&&) = delete;

    // Geometry & visibility
    const UiRect& bounds() const { return bounds_; }
    void setBounds(const UiRect& rect) { bounds_ = rect; }

    bool visible() const { return visible_; }
    void setVisible(bool v);

    bool enabled() const { return enabled_; }
    void setEnabled(bool e);

    bool focusable() const { return focusable_; }
    void setFocusable(const bool f) { focusable_ = f; }

    int tabIndex() const { return tabIndex_; }
    void setTabIndex(const int idx) { tabIndex_ = idx; }

    const std::string& tooltip() const { return tooltip_; }
    void setTooltip(std::string text) { tooltip_ = std::move(text); }

    const std::string& accessibleName() const { return accessibleName_; }
    void setAccessibleName(std::string name) { accessibleName_ = std::move(name); }

    // Effective hierarchy checks (walking ancestors so hidden/disabled containers propagate).
    bool isEffectivelyVisible() const;
    bool isEffectivelyEnabled() const;
    bool canReceiveFocus() const;

    // Common interactive state flags available to every control.
    // hovered / pressed / focused are synced automatically by UiInputRouter;
    // selected is controlled by the widget or its model.
    bool focused() const { return focused_; }
    void setFocused(bool f);

    bool selected() const { return selected_; }
    void setSelected(bool s);

    bool hovered() const { return hovered_; }
    void setHovered(bool h);

    bool pressed() const { return pressed_; }
    void setPressed(bool p);

    const UiSizeHint& sizeHint() const { return sizeHint_; }
    void setSizeHint(const UiSizeHint& hint);

    // Child hierarchy
    UiControl* parent() const { return parent_; }
    const std::vector<std::unique_ptr<UiControl>>& children() const { return children_; }

    UiControl* addChild(std::unique_ptr<UiControl> child);
    template <typename T, typename... Args>
    T* emplaceChild(Args&&... args) {
        auto ptr = std::make_unique<T>(std::forward<Args>(args)...);
        T* raw = ptr.get();
        addChild(std::move(ptr));
        return raw;
    }
    std::unique_ptr<UiControl> removeChild(UiControl* child);
    void clearChildren();

    // Pluggable LayoutManager
    void setLayoutManager(std::unique_ptr<LayoutManager> lm);
    LayoutManager* getLayoutManager() const { return layoutManager_.get(); }
    void invalidateLayout();
    virtual void layout(const LayoutContext& ctx);

    // Rendering & hit-testing
    virtual void render(UiMeshBuilder& mb, const UiRenderContext& ctx);
    virtual UiControl* hitTest(float px, float py);

    // Cursor & input event hooks (override in interactive controls)
    virtual platform::CursorShape cursorShape() const { return platform::CursorShape::Arrow; }
    virtual bool onMouseDown(float /*x*/, float /*y*/, int /*button*/, int /*mods*/) { return false; }
    virtual bool onMouseMove(float /*x*/, float /*y*/) { return false; }
    virtual bool onMouseUp(float /*x*/, float /*y*/, int /*button*/, int /*mods*/) { return false; }
    virtual void onMouseLeave() {}
    virtual void onFocusGained() {}
    virtual void onFocusLost() {}
    virtual bool onScroll(float /*dx*/, float /*dy*/) { return false; }
    virtual bool onKey(int /*key*/, int /*scancode*/, int /*action*/, int /*mods*/) { return false; }
    virtual bool onChar(uint32_t /*codepoint*/) { return false; }

    // Event-router & window-host binding (propagated automatically down the UiControl tree).
    void bindEventContext(UiInputRouter* router, IUiWindowHost* host);
    UiInputRouter* inputRouter() const { return inputRouter_; }
    IUiWindowHost* windowHost() const { return windowHost_; }

    void capturePointer();
    void releasePointer();
    void requestFocus();
    void clearFocus();
    void markDirty();

protected:
    virtual void renderSelf(UiMeshBuilder& /*mb*/, const UiRenderContext& /*ctx*/) {}

private:
    UiRect bounds_{};
    UiSizeHint sizeHint_{};
    bool visible_ = true;
    bool enabled_ = true;
    bool focusable_ = false;
    int tabIndex_ = 0;
    bool focused_ = false;
    bool selected_ = false;
    bool hovered_ = false;
    bool pressed_ = false;
    std::string tooltip_;
    std::string accessibleName_;
    UiControl* parent_ = nullptr;
    UiInputRouter* inputRouter_ = nullptr;
    IUiWindowHost* windowHost_ = nullptr;
    std::vector<std::unique_ptr<UiControl>> children_;
    std::unique_ptr<LayoutManager> layoutManager_;
};

// Generic callback-driven interactive control for custom viewport/canvas regions
// (e.g. thumbnail grid canvas) participating in UiInputRouter without custom subclasses.
class UiInteractiveControl : public UiControl {
public:
    std::function<platform::CursorShape()> onCursorShape;
    std::function<bool(float x, float y, int button, int mods)> onMouseDownCb;
    std::function<bool(float x, float y)> onMouseMoveCb;
    std::function<bool(float x, float y, int button, int mods)> onMouseUpCb;
    std::function<void()> onMouseLeaveCb;
    std::function<bool(float dx, float dy)> onScrollCb;

    platform::CursorShape cursorShape() const override {
        return onCursorShape ? onCursorShape() : platform::CursorShape::Arrow;
    }
    bool onMouseDown(const float x, const float y, const int button, const int mods) override {
        return onMouseDownCb ? onMouseDownCb(x, y, button, mods) : false;
    }
    bool onMouseMove(const float x, const float y) override {
        return onMouseMoveCb ? onMouseMoveCb(x, y) : false;
    }
    bool onMouseUp(const float x, const float y, const int button, const int mods) override {
        return onMouseUpCb ? onMouseUpCb(x, y, button, mods) : false;
    }
    void onMouseLeave() override {
        if (onMouseLeaveCb) onMouseLeaveCb();
    }
    bool onScroll(const float dx, const float dy) override {
        return onScrollCb ? onScrollCb(dx, dy) : false;
    }
};

// Lightweight styled container control (optional background fill, border, and corner radius).
class UiPanel : public UiControl {
public:
    ThemeColor background{0, 0, 0, 0};
    ThemeColor border{0, 0, 0, 0};
    float cornerRadiusDip = 0.0f;
    float borderThicknessPx = 0.0f;

protected:
    void renderSelf(UiMeshBuilder& mb, const UiRenderContext& ctx) override;
};
