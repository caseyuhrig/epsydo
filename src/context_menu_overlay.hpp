#pragma once

#include "ui_menu.hpp"
#include "ui_overlay.hpp"

#include <filesystem>
#include <vector>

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
    bool wantsClientHitTest(const ExplorerWindow& app, int cx, int cy) const override;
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
    bool open_ = false;
    std::vector<std::filesystem::path> paths_;
    std::filesystem::path folderTarget_;
    bool singleIsFolder_ = false;
    bool fromNavOrBreadcrumb_ = false;
};
