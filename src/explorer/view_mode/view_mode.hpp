#pragma once

#include <filesystem>
#include <string>

struct ExplorerWindow;

// Polymorphic view mode interface implemented by ImageViewMode, ExplorerViewMode, and EmptyFolderViewMode.
class IViewMode {
public:
    virtual ~IViewMode() = default;

    virtual const char* name() const = 0;
    virtual bool isExplorer() const { return false; }
    virtual bool isEmptyFolder() const { return false; }

    virtual void onTick(ExplorerWindow& app) = 0;
    virtual void onExternalFolderChange(ExplorerWindow& app) = 0;
    virtual void onDisplayChanged(ExplorerWindow& app) = 0;
    virtual void onDeleteAction(ExplorerWindow& app) = 0;
    virtual void onScroll(ExplorerWindow& app, double xoffset, double yoffset) = 0;
    virtual void onKey(ExplorerWindow& app, int key, int scancode, int action, int mods) = 0;
    virtual std::filesystem::path activeContextPath(const ExplorerWindow& app) const = 0;
    virtual std::string buildPinnedHudText(ExplorerWindow& app) const = 0;
};
