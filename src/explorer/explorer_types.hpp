#pragma once

#include "core/favorites.hpp"
#include "core/file_utils.hpp"
#include "core/logging.hpp"
#include "explorer/tile_overlays.hpp"
#include "platform/platform.hpp"
#include "ui/container_layouts.hpp"
#include "ui/ui_address_bar.hpp"
#include "ui/ui_dropdown_menu.hpp"
#include "ui/ui_scrollbar.hpp"
#include "ui/ui_split_pane.hpp"
#include "ui/ui_status_bar.hpp"
#include "ui/ui_tab_bar.hpp"
#include "ui/ui_toolbar.hpp"
#include "ui/ui_tree_view.hpp"
#include "ui/window_helpers.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

// Convenient unqualified aliases inside the Explorer application layer (all canonical
// implementations live in src/core/file_utils.{hpp,cpp} and src/core/logging.{hpp,cpp}).
using file_utils::formatBytes;
using file_utils::pathFromUtf8;
using file_utils::pathsEqual;
using file_utils::resolveFullPath;
using file_utils::resolveFullPathKeepLink;
using file_utils::stripTrailingSeparators;
using file_utils::utf8FromPath;

inline void log(const std::string& line) {
    app_log::logInfo(line);
}

inline void logError(const std::string& line) {
    app_log::logError(line);
}

inline void showUserMessage(const std::string& message, const bool isError) {
    const bool wroteConsole = platform::writeConsole(message);
    if (!wroteConsole) {
        platform::showMessageDialog(nullptr, "epsydo", message, isError);
    }
}

enum class WindowCommandKind {
    ShowContextMenu,
    CopyImage,
    CopyPath,
    Rename,
    ToggleThumbnailMode,
    ParentFolder,
    CycleSort,
    ToggleFavorite,
    ToggleFavoritesFilter,
    MoveFavorites,
    CheckDuplicates,
    FindSimilar,
    ToggleInfo,
    Delete,
    ToggleHud,
    ToggleSlideshow,
    ToggleAnimPause,
    StepAnimFrame,
    ResetZoom,
    RotateImage,
    FlipH,
    FlipV,
    ZoomImageAt,
    AdjustThumbSize,
    OpenSelectedThumb,
    ToggleFullscreen,
    ToggleBlackBackground,
    DisplayChanged,
    ThemeChanged,
    ToggleMaximize,
    ToggleExplorerChrome,
    ToggleCaptions,
    ToggleGalleryMode,
    NewTab,
    CloseTab,
    CycleTab,
    NavBack,
    NavForward,
    RefreshFolder,
    DropPath,
    StepFavorite,
    StepImage,
};

struct WindowCommand {
    WindowCommandKind kind;
    int intArg = 0;
    int intArg2 = 0;
    double doubleArg = 0.0;
    double doubleArg2 = 0.0;
    double doubleArg3 = 0.0;
    std::filesystem::path pathArg;

    static WindowCommand simple(const WindowCommandKind k) { return WindowCommand{k}; }
    static WindowCommand withDelta(const WindowCommandKind k, const int delta) {
        WindowCommand c{k};
        c.intArg = delta;
        return c;
    }
    static WindowCommand contextMenu(const int x, const int y) {
        WindowCommand c{WindowCommandKind::ShowContextMenu};
        c.intArg = x;
        c.intArg2 = y;
        return c;
    }
    static WindowCommand zoomAt(const double factor, const double cx, const double cy) {
        WindowCommand c{WindowCommandKind::ZoomImageAt};
        c.doubleArg = factor;
        c.doubleArg2 = cx;
        c.doubleArg3 = cy;
        return c;
    }
    static WindowCommand dropPath(std::filesystem::path p) {
        WindowCommand c{WindowCommandKind::DropPath};
        c.pathArg = std::move(p);
        return c;
    }
};

struct ExplorerTabView {
    std::string title;
    std::filesystem::path directory;
    int iconLayer = -1;
    bool active = false;
};

class ExplorerTabModel final : public IUiTabModel {
public:
    std::vector<ExplorerTabView> items;

    size_t tabCount() const override { return items.size(); }
    const std::string& tabTitle(const size_t index) const override { return items[index].title; }
    int tabIconLayer(const size_t index) const override { return items[index].iconLayer; }
    bool tabActive(const size_t index) const override { return items[index].active; }
};

using ExplorerNavRow = UiTreeRow;

enum class ExplorerDropdownKind {
    None,
    Sort,
    View,
    Filter,
    Tools,
};

enum class ExplorerFilterType {
    All,
    Images,
    Videos,
    Animated,
    Folders,
};

enum class ExplorerOrientationFilter {
    Any,
    Landscape,
    Portrait,
    Square,
};

enum class ExplorerMenuAction {
    None,
    SortLastModified,
    SortName,
    SortAscending,
    SortDescending,
    ViewGridUniform,
    ViewGalleryJustified,
    SizeExtraLarge,
    SizeLarge,
    SizeMedium,
    SizeSmall,
    SizeCompact,
    ToggleFilenames,
    ToggleOnlineMediaArt,
    ToggleMoviePosters,
    ConfigureTmdbApiKey,
    ToggleFavoritesOnly,
    ToggleMinimalMode,
    FilterTypeAll,
    FilterTypeImages,
    FilterTypeVideos,
    FilterTypeAnimated,
    FilterTypeFolders,
    FilterOrientAny,
    FilterOrientLandscape,
    FilterOrientPortrait,
    FilterOrientSquare,
    FilterClearAll,
    ToolExactDuplicates,
    ToolFindSimilar,
    ToolMoveFavorites,
};

enum class ExplorerActionId {
    None,
    TabSelect,
    TabClose,
    TabNew,
    CaptionMinimize,
    CaptionMaximize,
    CaptionClose,
    NavBack,
    NavForward,
    NavUp,
    NavRefresh,
    BreadcrumbClick,
    SearchBoxClick,
    SearchClear,
    CmdNewFolder,
    CmdRename,
    CmdDelete,
    CmdSortMenu,
    CmdViewMenu,
    CmdFilterMenu,
    CmdToolsMenu,
    CmdThumbSmaller,
    CmdThumbLarger,
    CmdToggleChrome,
    NavTreeToggleExpand,
    NavTreeActivate,
    NavScrollbar,
    GridScrollbar,
    NavSplitter,
    CaptionDrag,
    GridArea,
};

struct ExplorerHitResult {
    ExplorerActionId action = ExplorerActionId::None;
    int index = -1;       // Tab index, breadcrumb index, or nav row index
    uint64_t nodeId = 0;  // For nav tree rows
    UiScrollbarPart scrollbarPart = UiScrollbarPart::None;

    bool operator==(const ExplorerHitResult&) const = default;
};

// Non-owning handles to the reusable UiControl tree owned by UiWindow::rootControl.
struct ExplorerControls {
    UiTabBar* tabBar = nullptr;
    UiAddressBar* addressBar = nullptr;
    UiToolbar* commandToolbar = nullptr;
    UiSplitPane* bodySplit = nullptr;
    UiTreeView* navTree = nullptr;
    UiControl* gridArea = nullptr;
    UiScrollbar* gridScrollbar = nullptr;
    UiStatusBar* statusBar = nullptr;
};

struct ExplorerTab {
    std::filesystem::path directory;
    std::vector<std::filesystem::path> backHistory;
    std::vector<std::filesystem::path> forwardHistory;
    std::filesystem::path selectedPath;
    double scrollY = 0.0;
    bool favoritesOnly = false;
};

struct ExplorerNavNode {
    platform::NavNode node;
    int depth = 0;
    bool expanded = false;
    bool childrenLoaded = false;
    std::vector<ExplorerNavNode> children;
};
using NavTreeItem = ExplorerNavNode;
