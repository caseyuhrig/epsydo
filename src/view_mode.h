#pragma once

#include <filesystem>
#include <string>

struct ExplorerWindow;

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

class ImageViewMode final : public IViewMode {
public:
    const char* name() const override { return "Image"; }
    void onTick(ExplorerWindow& app) override;
    void onExternalFolderChange(ExplorerWindow& app) override;
    void onDisplayChanged(ExplorerWindow& app) override;
    void onDeleteAction(ExplorerWindow& app) override;
    void onScroll(ExplorerWindow& app, double xoffset, double yoffset) override;
    void onKey(ExplorerWindow& app, int key, int scancode, int action, int mods) override;
    std::filesystem::path activeContextPath(const ExplorerWindow& app) const override;
    std::string buildPinnedHudText(ExplorerWindow& app) const override;
};

class ExplorerViewMode final : public IViewMode {
public:
    const char* name() const override { return "Explorer"; }
    bool isExplorer() const override { return true; }
    void onTick(ExplorerWindow& app) override;
    void onExternalFolderChange(ExplorerWindow& app) override;
    void onDisplayChanged(ExplorerWindow& app) override;
    void onDeleteAction(ExplorerWindow& app) override;
    void onScroll(ExplorerWindow& app, double xoffset, double yoffset) override;
    void onKey(ExplorerWindow& app, int key, int scancode, int action, int mods) override;
    std::filesystem::path activeContextPath(const ExplorerWindow& app) const override;
    std::string buildPinnedHudText(ExplorerWindow& app) const override;
};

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
