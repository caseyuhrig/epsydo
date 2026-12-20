#pragma once

#include <filesystem>
#include <string>

struct ViewerApp;

class IViewMode {
public:
    virtual ~IViewMode() = default;

    virtual const char* name() const = 0;
    virtual bool isExplorer() const { return false; }
    virtual bool isEmptyFolder() const { return false; }

    virtual void onTick(ViewerApp& app) = 0;
    virtual void onExternalFolderChange(ViewerApp& app) = 0;
    virtual void onDisplayChanged(ViewerApp& app) = 0;
    virtual void onDeleteAction(ViewerApp& app) = 0;
    virtual void onScroll(ViewerApp& app, double xoffset, double yoffset) = 0;
    virtual void onKey(ViewerApp& app, int key, int scancode, int action, int mods) = 0;
    virtual std::filesystem::path activeContextPath(const ViewerApp& app) const = 0;
    virtual std::string buildPinnedHudText(ViewerApp& app) const = 0;
};

class ImageViewMode final : public IViewMode {
public:
    const char* name() const override { return "Image"; }
    void onTick(ViewerApp& app) override;
    void onExternalFolderChange(ViewerApp& app) override;
    void onDisplayChanged(ViewerApp& app) override;
    void onDeleteAction(ViewerApp& app) override;
    void onScroll(ViewerApp& app, double xoffset, double yoffset) override;
    void onKey(ViewerApp& app, int key, int scancode, int action, int mods) override;
    std::filesystem::path activeContextPath(const ViewerApp& app) const override;
    std::string buildPinnedHudText(ViewerApp& app) const override;
};

class ExplorerViewMode final : public IViewMode {
public:
    const char* name() const override { return "Explorer"; }
    bool isExplorer() const override { return true; }
    void onTick(ViewerApp& app) override;
    void onExternalFolderChange(ViewerApp& app) override;
    void onDisplayChanged(ViewerApp& app) override;
    void onDeleteAction(ViewerApp& app) override;
    void onScroll(ViewerApp& app, double xoffset, double yoffset) override;
    void onKey(ViewerApp& app, int key, int scancode, int action, int mods) override;
    std::filesystem::path activeContextPath(const ViewerApp& app) const override;
    std::string buildPinnedHudText(ViewerApp& app) const override;
};

class EmptyFolderViewMode final : public IViewMode {
public:
    const char* name() const override { return "EmptyFolder"; }
    bool isEmptyFolder() const override { return true; }
    void onTick(ViewerApp& app) override;
    void onExternalFolderChange(ViewerApp& app) override;
    void onDisplayChanged(ViewerApp& app) override;
    void onDeleteAction(ViewerApp& app) override;
    void onScroll(ViewerApp& app, double xoffset, double yoffset) override;
    void onKey(ViewerApp& app, int key, int scancode, int action, int mods) override;
    std::filesystem::path activeContextPath(const ViewerApp& app) const override;
    std::string buildPinnedHudText(ViewerApp& app) const override;
};
