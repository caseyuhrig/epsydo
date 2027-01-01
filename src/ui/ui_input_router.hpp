#pragma once

#include "platform/platform.hpp"
#include "ui/ui_control.hpp"
#include "ui/ui_overlay.hpp"

#include <cstdint>

// Generic window input router managing overlay precedence, control hover/enter/leave,
// pointer capture (for drags leaving control bounds), keyboard focus, and cursor shape.
class UiInputRouter {
public:
    void setRoot(UiControl* root) { root_ = root; }
    UiControl* root() const { return root_; }

    void setOverlays(IUiOverlayStack* overlays) { overlays_ = overlays; }
    IUiOverlayStack* overlays() const { return overlays_; }

    UiControl* hovered() const { return hovered_; }
    UiControl* pressed() const { return pressed_; }
    UiControl* captured() const { return captured_; }
    UiControl* focused() const { return focused_; }

    void capturePointer(UiControl* control) { captured_ = control; }
    void releasePointer(UiControl* control = nullptr);
    void setFocus(UiControl* control);
    void clearFocus();
    // Moves keyboard focus to the next/previous focusable, visible, enabled control in tree/tabIndex order.
    UiControl* focusNext(bool wrap = true);
    UiControl* focusPrev(bool wrap = true);
    void clearAll();
    void detachControl(const UiControl* control);
    void detachSubtree(const UiControl* subtreeRoot);

    bool dispatchMouseMove(IUiWindowHost* host, float x, float y);
    bool dispatchMouseDown(IUiWindowHost* host, float x, float y, int button, int mods);
    bool dispatchMouseUp(IUiWindowHost* host, float x, float y, int button, int mods);
    void dispatchMouseLeave(IUiWindowHost* host);
    bool dispatchScroll(IUiWindowHost* host, float dx, float dy);
    bool dispatchKey(IUiWindowHost* host, int key, int scancode, int action, int mods);
    bool dispatchChar(IUiWindowHost* host, uint32_t codepoint);

    platform::CursorShape desiredCursor() const;

private:
    void updateHover(float x, float y);

    UiControl* root_ = nullptr;
    IUiOverlayStack* overlays_ = nullptr;
    UiControl* hovered_ = nullptr;
    UiControl* pressed_ = nullptr;
    UiControl* captured_ = nullptr;
    UiControl* focused_ = nullptr;
};
