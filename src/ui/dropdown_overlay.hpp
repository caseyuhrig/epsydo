#pragma once

#include "ui/ui_menu.hpp"
#include "ui/ui_overlay.hpp"

#include <functional>

// Non-blocking anchored toolbar dropdown overlay hosted in UiOverlayStack.
// Powered by UiMenu for unified layout, keyboard navigation, color-swatch picking,
// hover tracking, outside-click dismissal, and floating Vulkan rendering.
class DropdownOverlay final : public UiOverlay {
public:
    struct Callbacks {
        // Populates the dropdown's UiMenuModel and anchor point (client px). Returns false if unavailable.
        std::function<bool(float dpi, UiMenuModel& outModel, float& outAnchorX, float& outAnchorY)> buildMenu;
        std::function<void(int actionId)> onInvokeItem;
        std::function<void(int colorIndex)> onSelectColor;
        std::function<void()> onDismiss;
        // Optional hooks when hovering or pressing outside the popup rect (e.g., toolbar trigger buttons).
        std::function<bool(float px, float py)> onHoverOutside;
        std::function<bool(float px, float py)> onPressOutside;
    };

    bool isOpen() const { return open_; }
    void open(Callbacks callbacks);
    bool close();
    void invalidateLayout() { layoutDirty_ = true; }

    bool isVisible(const IUiWindowHost&) const override { return open_; }
    bool wantsClientHitTest(const IUiWindowHost&, int cx, int cy) const override;
    bool onKey(IUiWindowHost& host, int key, int scancode, int action, int mods) override;
    bool onMouseButton(IUiWindowHost& host, int button, int action, int mods, double cx, double cy) override;
    bool onCursorPos(IUiWindowHost& host, double cx, double cy) override;
    bool onScroll(IUiWindowHost& host, double xoffset, double yoffset) override;
    void clearLayout() override;
    void appendMesh(
            IUiWindowHost& host,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices) override;

private:
    void ensureMenuReady(int uiW, int uiH, float dpi, UiFontAtlas& font);

    bool open_ = false;
    bool layoutDirty_ = true;
    int lastW_ = 0;
    int lastH_ = 0;
    float lastDpi_ = 0.0f;
    UiMenu menu_;
    Callbacks callbacks_;
};
