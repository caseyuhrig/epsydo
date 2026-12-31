#pragma once

#include "ui_font.hpp"
#include "ui_primitives.hpp"

#include <cstdint>
#include <vector>

struct ExplorerWindow;

// Abstract base class for all non-blocking popup overlays rendered above Explorer View or Image View.
// UiOverlayStack routes input top-to-bottom (Modal -> ContextMenu -> Toast) and renders bottom-to-top,
// eliminating scattered overlay checks across input handlers, hit-testing, cursor auto-hide, and rendering.
class UiOverlay {
public:
    virtual ~UiOverlay() = default;

    virtual bool isVisible(const ExplorerWindow& app) const = 0;
    virtual bool blocksCursorAutoHide(const ExplorerWindow& app) const { return isVisible(app); }
    virtual bool wantsClientHitTest(const ExplorerWindow& app, int /*cx*/, int /*cy*/) const { return isVisible(app); }
    virtual bool blocksHoverPreview(const ExplorerWindow& app) const { return isVisible(app); }

    // Return true if the input event was consumed by this overlay.
    virtual bool onKey(ExplorerWindow&, int /*key*/, int /*scancode*/, int /*action*/, int /*mods*/) { return false; }
    virtual bool onChar(ExplorerWindow&, unsigned int /*codepoint*/) { return false; }
    virtual bool onMouseButton(
            ExplorerWindow&, int /*button*/, int /*action*/, int /*mods*/, double /*cx*/, double /*cy*/) {
        return false;
    }
    virtual bool onCursorPos(ExplorerWindow&, double /*cx*/, double /*cy*/) { return false; }
    virtual bool onScroll(ExplorerWindow&, double /*xoffset*/, double /*yoffset*/) { return false; }

    virtual void clearLayout() {}

    virtual void appendMesh(
            ExplorerWindow& app,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices) = 0;
};
