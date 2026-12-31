#pragma once

#include "explorer_context_menu.h"
#include "modal_dialog.h"
#include "toast_overlay.h"
#include "ui_font.h"
#include "ui_menu.h"
#include "ui_primitives.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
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
    virtual bool wantsClientHitTest(const ExplorerWindow& app) const { return isVisible(app); }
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

    bool isVisible(const ExplorerWindow& app) const override;
    bool blocksCursorAutoHide(const ExplorerWindow&) const override { return hovered_; }
    bool wantsClientHitTest(const ExplorerWindow&) const override { return false; }
    bool blocksHoverPreview(const ExplorerWindow&) const override { return false; }

    bool onMouseButton(ExplorerWindow& app, int button, int action, int mods, double cx, double cy) override;
    bool onCursorPos(ExplorerWindow& app, double cx, double cy) override;
    void clearLayout() override { layout_ = {}; }
    void appendMesh(
            ExplorerWindow& app,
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

// Non-blocking cascading context menu overlay backed by UiMenu.
class ContextMenuOverlay final : public UiOverlay {
public:
    bool isOpen() const { return menu_.isOpen(); }
    bool hasTargetState() const { return !paths_.empty() || !folderTarget_.empty(); }

    const std::vector<std::filesystem::path>& targetPaths() const { return paths_; }
    const std::filesystem::path& folderTarget() const { return folderTarget_; }
    bool singleIsFolder() const { return singleIsFolder_; }
    bool fromNavOrBreadcrumb() const { return fromNavOrBreadcrumb_; }

    void open(
            UiMenuModel model,
            float anchorX,
            float anchorY,
            std::vector<std::filesystem::path> paths,
            std::filesystem::path folderTarget,
            bool singleIsFolder,
            bool fromNavOrBreadcrumb);
    void layout(int uiW, int uiH, float dpi, UiFontAtlas& font);
    bool close();

    bool isVisible(const ExplorerWindow&) const override { return menu_.isOpen(); }
    bool onKey(ExplorerWindow& app, int key, int scancode, int action, int mods) override;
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

private:
    UiMenu menu_;
    std::vector<std::filesystem::path> paths_;
    std::filesystem::path folderTarget_;
    bool singleIsFolder_ = false;
    bool fromNavOrBreadcrumb_ = false;
};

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

// Ordered stack owning all popup overlays for a window.
class UiOverlayStack {
public:
    ToastOverlay toast;
    ContextMenuOverlay contextMenu;
    ModalOverlay modal;

    bool anyVisible(const ExplorerWindow& app) const;
    bool wantsClientHitTest(const ExplorerWindow& app) const;
    bool blocksCursorAutoHide(const ExplorerWindow& app) const;
    bool blocksHoverPreview(const ExplorerWindow& app) const;

    bool dispatchKey(ExplorerWindow& app, int key, int scancode, int action, int mods);
    bool dispatchChar(ExplorerWindow& app, unsigned int codepoint);
    bool dispatchMouseButton(ExplorerWindow& app, int button, int action, int mods, double cx, double cy);
    bool dispatchCursorPos(ExplorerWindow& app, double cx, double cy);
    bool dispatchScroll(ExplorerWindow& app, double xoffset, double yoffset);

    void clearLayouts();
    void appendMeshes(
            ExplorerWindow& app,
            int uiOffX, int uiOffY, int uiW, int uiH,
            float dpi,
            UiFontAtlas& font,
            std::vector<UiVertex>& vertices,
            std::vector<uint32_t>& indices);

private:
    // Ordered bottom-to-top for rendering; iterated in reverse for top-down input routing.
    std::array<UiOverlay*, 3> layers() { return {&toast, &contextMenu, &modal}; }
    std::array<const UiOverlay*, 3> layers() const { return {&toast, &contextMenu, &modal}; }
};
