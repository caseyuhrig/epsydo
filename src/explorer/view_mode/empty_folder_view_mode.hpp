#pragma once

#include "explorer/view_mode/view_mode.hpp"

class EmptyFolderViewMode final : public IViewMode {
public:
    const char* name() const override { return "EmptyFolder"; }
    bool isEmptyFolder() const override { return true; }
    void onTick(ExplorerWindow& app) override;
    void onExternalFolderChange(ExplorerWindow& app) override;
    void onDisplayChanged(ExplorerWindow& app) override;
    void onDeleteAction(ExplorerWindow& app) override;
    void onScroll(ExplorerWindow& app, double xoffset, double yoffset) override;
    void onKey(ExplorerWindow& app, int key, int scancode, int action, int mods) override;
    std::filesystem::path activeContextPath(const ExplorerWindow& app) const override;
    std::string buildPinnedHudText(ExplorerWindow& app) const override;
};
