#pragma once

#include "ui/ui_overlay.hpp"

// Topmost blocking Vulkan modal dialog overlay (confirm, input, progress).
class ModalOverlay final : public UiOverlay {
public:
    bool isVisible(const IUiWindowHost& host) const override;
    bool onKey(IUiWindowHost& host, int key, int scancode, int action, int mods) override;
    bool onChar(IUiWindowHost& host, unsigned int codepoint) override;
    bool onMouseButton(IUiWindowHost& host, int button, int action, int mods, double cx, double cy) override;
    bool onCursorPos(IUiWindowHost& host, double cx, double cy) override;
    bool onScroll(IUiWindowHost& host, double xoffset, double yoffset) override;
    void appendMesh(
            IUiWindowHost& host,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices) override;
};
