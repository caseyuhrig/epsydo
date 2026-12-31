#pragma once

#include "ui/ui_font.hpp"
#include "ui/ui_overlay.hpp"
#include "ui/ui_primitives.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

struct ToastNotification {
    ModalTone tone = ModalTone::Info;
    std::string title;
    std::string message;
    float opacity = 1.0f;
    float yOffsetPx = 0.0f;  // Positive shifts downward (used for rise-in / fade-down motion)
    bool closeHovered = false;
};

struct ToastLayout {
    UiRect card;
    UiRect closeBtn;
};

// Computes layout and appends a styled toast notification popup (left color bar, tone icon,
// dark gray/black card matching our modal dialogs, fuzzy drop shadow, and dismiss X) into the Vulkan UI mesh.
ToastLayout computeToastLayout(
        int fbWidth, int fbHeight, float dpiScale,
        float areaLeft, float areaRight, float bottomMarginPx,
        const ToastNotification& toast,
        UiFontAtlas& font);

bool hitTestToastClose(const ToastLayout& layout, float clientX, float clientY);

void appendToastNotificationMesh(
        int fbWidth, int fbHeight, float dpiScale,
        const ToastLayout& layout,
        const ToastNotification& toast,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices);

// Non-blocking animated toast notification overlay.
class ToastOverlay final : public UiOverlay {
public:
    static constexpr int64_t FADE_IN_MS = 220;
    static constexpr int64_t FADE_OUT_MS = 260;

    bool isActive() const { return active_ && (!title_.empty() || !message_.empty()); }
    bool isHovered() const { return hovered_; }

    void show(const std::string& title, const std::string& message, ModalTone tone, int holdMs, bool playChime);
    void dismiss();
    bool isAnimating(bool modalBlocking) const;
    void currentAnim(float dpi, float& outOpacity, float& outYOffsetPx) const;
    // Returns true if the toast visual state changed and needs a redraw.
    bool tick(bool modalBlocking);

    bool isVisible(const IUiWindowHost& host) const override;
    bool blocksCursorAutoHide(const IUiWindowHost&) const override { return hovered_; }
    bool wantsClientHitTest(const IUiWindowHost&, int, int) const override { return false; }
    bool blocksHoverPreview(const IUiWindowHost&) const override { return false; }

    bool onMouseButton(IUiWindowHost& host, int button, int action, int mods, double cx, double cy) override;
    bool onCursorPos(IUiWindowHost& host, double cx, double cy) override;
    void clearLayout() override { layout_ = {}; }
    void appendMesh(
            IUiWindowHost& host,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices) override;

private:
    std::string title_;
    std::string message_;
    ModalTone tone_ = ModalTone::Info;
    bool active_ = false;
    int64_t elapsedMs_ = 0;
    int64_t holdMs_ = 2000;
    std::chrono::steady_clock::time_point lastTick_{};
    ToastLayout layout_{};
    bool hovered_ = false;
    bool closeHovered_ = false;
};
