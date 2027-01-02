#pragma once

#include "platform/platform.hpp"
#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_input_router.hpp"
#include "ui/ui_overlay_stack.hpp"
#include "ui/ui_primitives.hpp"
#include "ui/ui_window_host.hpp"

#include <memory>

// Reusable base class for themed, borderless Vulkan application windows.
// Owns the window's Theme, root UiControl (with pluggable LayoutManager),
// UiOverlayStack (Toast -> Dropdown -> ContextMenu -> Modal), UiInputRouter,
// and frameless window border helpers.
class UiWindow : public IUiWindowHost {
public:
    UiWindow();
    ~UiWindow() override = default;
    UiWindow(const UiWindow&) = delete;
    UiWindow& operator=(const UiWindow&) = delete;
    UiWindow(UiWindow&&) = delete;
    UiWindow& operator=(UiWindow&&) = delete;

    // Reusable window UI infrastructure
    Theme theme;
    UiControl rootControl;
    UiOverlayStack overlays;
    UiInputRouter inputRouter;
    bool uiDirty = true;

    // LayoutManager installed on rootControl
    void setLayoutManager(std::unique_ptr<LayoutManager> lm);
    LayoutManager* getLayoutManager() const;
    void performLayout(int fbWidth, int fbHeight, bool maximized = false);

    // Frameless window border helpers
    int computeBorderPx(float dpiScale, bool maximized) const;
    platform::ChromeHit hitTestWindowChrome(
            int fbWidth, int fbHeight, float dpiScale, bool maximized,
            float px, float py, bool isCaptionDrag) const;
    void drawWindowBorder(
            UiMeshBuilder& mb,
            int fbWidth, int fbHeight, float dpiScale,
            int borderPx, bool focused) const;

    // Default IUiWindowHost implementations (subclasses override only what they need)
    const Theme& uiTheme() const override { return theme; }
    void markUiDirty() override {
        uiDirty = true;
        onUiDirty();
    }
    bool isModalActive() const override { return false; }
    ModalDialogState& modalState() override;
    const ModalDialogState& modalState() const override;
    ModalDialogLayout& modalLayout() override;
    void clearModalLayout() override {}
    void tryConfirmActiveModal() override {}
    void dismissToast() override {
        overlays.toast.dismiss();
        markUiDirty();
    }
    void contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const override {
        outOffX = 0; outOffY = 0; outW = 0; outH = 0;
    }
    void closeContextMenu() override { overlays.contextMenu.close(); }
    void invokeContextMenuAction(int) override {}

protected:
    virtual void onUiDirty() {}
};
