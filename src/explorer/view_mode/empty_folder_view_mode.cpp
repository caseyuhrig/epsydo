#include "explorer/view_mode/empty_folder_view_mode.hpp"
#include "explorer/explorer_window.hpp"

#include <GLFW/glfw3.h>

#include <optional>
#include <string>
#include <vector>

void EmptyFolderViewMode::onTick(ExplorerWindow&) {}

void EmptyFolderViewMode::onExternalFolderChange(ExplorerWindow& app) {
    if (app.modals.isTransferInProgress()) return;
    const std::filesystem::path watchedDir = app.activeFolderPath();
    if (watchedDir.empty()) return;

    app.folderIndex.refresh(std::nullopt);
    const std::vector<std::filesystem::path> latestDirs = app.folderIndex.allDirectories();
    const std::vector<std::filesystem::path> latest = app.folderIndex.allFiles();
    const std::vector<std::filesystem::path> latestOther = app.folderIndex.allOtherFiles();
    app.favorites.reloadIfChanged();
    log("External folder change in " + utf8FromPath(watchedDir)
            + " (images=" + std::to_string(latest.size())
            + ", dirs=" + std::to_string(latestDirs.size())
            + ", other=" + std::to_string(latestOther.size()) + ")");

    if (!latest.empty()) {
        for (size_t i = 0; i < latest.size(); i++) {
            if (const std::optional<std::filesystem::path> chosen = app.folderIndex.selectIndex(i);
                chosen.has_value() && app.imageView.loadImage(*chosen, true, false)) {
                return;
            }
        }
    }
    if (!latestDirs.empty() || !latestOther.empty()) {
        app.nav.navigateDirectory(watchedDir);
    }
}

void EmptyFolderViewMode::onDisplayChanged(ExplorerWindow& app) {
    if (app.activeWindow() == nullptr) return;
    const MonitorBounds monitor = monitorForWindow(app.activeWindow());
    log("Display configuration changed: active monitor " + std::to_string(monitor.width)
            + "x" + std::to_string(monitor.height)
            + " at (" + std::to_string(monitor.x) + "," + std::to_string(monitor.y) + ")");
    app.needsRender = true;
}

void EmptyFolderViewMode::onDeleteAction(ExplorerWindow&) {}

void EmptyFolderViewMode::onScroll(ExplorerWindow&, double, double) {}

void EmptyFolderViewMode::onKey(ExplorerWindow& app, const int key, int, const int action, const int mods) {
    if (app.commands.handleSharedViewKey(key, action, mods)) return;
    if (action == GLFW_PRESS && key == GLFW_KEY_ESCAPE) {
        if (app.modals.openDropdown() != ExplorerDropdownKind::None) {
            app.modals.closeDropdown();
        } else if (app.windowHost.isMetadataWindowOpen()) {
            app.closeMetadataWindow();
        } else if (app.launchedIntoExplorer) {
            app.commands.enqueue(WindowCommandKind::ToggleThumbnailMode);
        } else {
            app.closeRequested = true;
        }
    }
}

std::filesystem::path EmptyFolderViewMode::activeContextPath(const ExplorerWindow&) const {
    return {};
}

std::string EmptyFolderViewMode::buildPinnedHudText(ExplorerWindow&) const {
    return "No image";
}
