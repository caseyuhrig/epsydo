#pragma once

#include "ui/ui_overlay.hpp"

#include <string>

// Non-blocking bottom HUD status pill overlay rendered directly via UiMeshBuilder + UiFontAtlas.
class HudOverlay final : public UiOverlay {
public:
    bool isPinned() const { return pinned_; }
    void setPinned(const bool pinned) { pinned_ = pinned; }
    bool togglePinned() {
        pinned_ = !pinned_;
        return pinned_;
    }

    // Updates HUD text/opacity. Returns true if visible content changed and the UI mesh should rebuild.
    bool setContent(std::string text, float opacity);

    bool isVisible(const IUiWindowHost&) const override {
        return !text_.empty() && opacity_ > 0.005f;
    }

    void appendMesh(
            IUiWindowHost& host,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices) override;

private:
    bool pinned_ = false;
    std::string text_;
    float opacity_ = 0.0f;
};
