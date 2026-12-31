#pragma once

#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"
#include "ui/ui_window_host.hpp"

#include <cstdint>
#include <vector>

// Base interface for non-blocking popup UI overlays (toasts, context menus, modal dialogs).
// UiOverlayStack routes input top-to-bottom (Modal -> ContextMenu -> Toast) and renders bottom-to-top,
// keeping input consumption, cursor shapes, hit-testing, and Vulkan mesh emission uniform.
class UiOverlay {
public:
    virtual ~UiOverlay() = default;

    virtual bool isVisible(const IUiWindowHost& host) const = 0;
    virtual bool blocksCursorAutoHide(const IUiWindowHost& host) const { return isVisible(host); }
    virtual bool wantsClientHitTest(const IUiWindowHost& host, int /*cx*/, int /*cy*/) const { return isVisible(host); }
    virtual bool blocksHoverPreview(const IUiWindowHost& host) const { return isVisible(host); }

    // Return true if the overlay consumed the event and it should not pass through to layers below.
    virtual bool onKey(IUiWindowHost&, int /*key*/, int /*scancode*/, int /*action*/, int /*mods*/) { return false; }
    virtual bool onChar(IUiWindowHost&, unsigned int /*codepoint*/) { return false; }
    virtual bool onMouseButton(
            IUiWindowHost&, int /*button*/, int /*action*/, int /*mods*/, double /*cx*/, double /*cy*/) {
        return false;
    }
    virtual bool onCursorPos(IUiWindowHost&, double /*cx*/, double /*cy*/) { return false; }
    virtual bool onScroll(IUiWindowHost&, double /*xoffset*/, double /*yoffset*/) { return false; }

    virtual void clearLayout() {}

    virtual void appendMesh(
            IUiWindowHost& host,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices) = 0;
};

// Lightweight input-dispatch interface implemented by UiOverlayStack so UiInputRouter
// stays decoupled from concrete overlay implementations.
class IUiOverlayStack {
public:
    virtual ~IUiOverlayStack() = default;
    virtual bool dispatchKey(IUiWindowHost& host, int key, int scancode, int action, int mods) = 0;
    virtual bool dispatchChar(IUiWindowHost& host, unsigned int codepoint) = 0;
    virtual bool dispatchMouseButton(IUiWindowHost& host, int button, int action, int mods, double cx, double cy) = 0;
    virtual bool dispatchCursorPos(IUiWindowHost& host, double cx, double cy) = 0;
    virtual bool dispatchScroll(IUiWindowHost& host, double xoffset, double yoffset) = 0;
};
