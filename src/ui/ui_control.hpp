#pragma once

#include "platform/platform.hpp"
#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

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
    void setEnabled(const bool e) { enabled_ = e; }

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
    virtual bool onScroll(float /*dx*/, float /*dy*/) { return false; }
    virtual bool onKey(int /*key*/, int /*scancode*/, int /*action*/, int /*mods*/) { return false; }
    virtual bool onChar(uint32_t /*codepoint*/) { return false; }

protected:
    virtual void renderSelf(UiMeshBuilder& /*mb*/, const UiRenderContext& /*ctx*/) {}

private:
    UiRect bounds_{};
    UiSizeHint sizeHint_{};
    bool visible_ = true;
    bool enabled_ = true;
    UiControl* parent_ = nullptr;
    std::vector<std::unique_ptr<UiControl>> children_;
    std::unique_ptr<LayoutManager> layoutManager_;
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
