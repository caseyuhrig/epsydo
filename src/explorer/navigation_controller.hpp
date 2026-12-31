#pragma once

#include "explorer/app_types.hpp"
#include "explorer/explorer_ui.hpp"
#include "platform/platform.hpp"
#include "core/settings.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

struct ExplorerWindow;

// Handles Explorer folder navigation, multi-tab management & tear-off, shell namespace
// navigation tree, breadcrumbs, per-folder view settings, and Explorer <-> Image View
// transitions for an ExplorerWindow.
class NavigationController {
public:
    explicit NavigationController(ExplorerWindow& win) : win_(win) {}

    void applyFolderSettings(const std::filesystem::path& dirPath);
    void updateFolderSettings(const std::function<void(AppSettings&)>& mutator) const;
    static WindowRect defaultExplorerWindowRect(const MonitorBounds& monitor);
    void ensureNavTreeLoaded();
    static NavTreeItem* findNavTreeItem(std::vector<NavTreeItem>& items, uint64_t nodeId);
    void flattenNavTree(
            const std::vector<NavTreeItem>& items,
            const std::filesystem::path& activeDir,
            std::vector<ExplorerNavRow>& out);
    static std::vector<ExplorerBreadcrumb> buildBreadcrumbsForPath(const std::filesystem::path& dirPath);
    static std::string folderDisplayName(const std::filesystem::path& dirPath);
    void syncActiveTabState(const std::filesystem::path& dir);
    const std::string& cachedThumbFilenameUtf8(size_t idx);
    void prepareExplorerStateAndRegions(int fbWidth, int fbHeight);
    void scrollNavToThumbTop(float desiredThumbY0);
    void navigateDirectory(
            const std::filesystem::path& dirPath,
            const std::optional<std::filesystem::path>& focusChildPath = std::nullopt,
            bool recordHistory = true,
            std::optional<double> restoreScrollY = std::nullopt,
            int maxPreloadMs = 380);
    void navigateBackInTab();
    void navigateForwardInTab();
    void openNewTab(const std::filesystem::path& dirPath);
    void openFolderInNewWindow(const std::filesystem::path& dirPath);
    void switchTab(size_t idx);
    void closeTab(size_t idx, int maxPreloadMs = 380);
    void cancelTabDrag();
    void detachTabToNewWindow(size_t idx, float clientDropX, float clientDropY);
    void toggleChrome();
    void toggleThumbCaptions();
    void setThumbGalleryMode(bool enabled);
    void scheduleMediaArtForCurrentFolder();
    void setOnlineMediaArt(bool enabled);
    void setUseMoviePosters(bool enabled);
    void promptTmdbApiKey();
    void setThumbCellSizePreset(int px);
    void toggleMaximize();
    void refreshCurrentFolder();
    void navigateToParentFolder();
    void enterThumbnailMode();
    void exitThumbnailModeAndOpenSelected(
            bool toggledByKey = false,
            std::optional<ViewSizeMode> initialViewSizeMode = std::nullopt,
            bool startSlideshow = false);
    void openDirectoryInThumbnails(const std::filesystem::path& dirPath);

private:
    ExplorerWindow& win_;
};
