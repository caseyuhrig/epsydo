#pragma once

#include "ui_overlay.hpp"

// Modal dialog overlay (confirm, input, and non-blocking progress dialogs).
class ModalOverlay final : public UiOverlay {
public:
    bool isVisible(const ExplorerWindow& app) const override;
    bool onKey(ExplorerWindow& app, int key, int scancode, int action, int mods) override;
    bool onChar(ExplorerWindow& app, unsigned int codepoint) override;
    bool onMouseButton(ExplorerWindow& app, int button, int action, int mods, double cx, double cy) override;
    bool onCursorPos(ExplorerWindow& app, double cx, double cy) override;
    bool onScroll(ExplorerWindow& app, double xoffset, double yoffset) override;
    void appendMesh(
            ExplorerWindow& app,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices) override;
};
