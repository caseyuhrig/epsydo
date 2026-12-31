#pragma once

#include "explorer/tile_overlays.hpp"
#include "platform/platform.hpp"
#include "ui/layout_manager.hpp"
#include "ui/theme.hpp"
#include "ui/ui_breadcrumb_bar.hpp"
#include "ui/ui_dropdown_menu.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"
#include "ui/ui_scrollbar.hpp"
#include "ui/ui_search_box.hpp"
#include "ui/ui_status_bar.hpp"
#include "ui/ui_tab_bar.hpp"
#include "ui/ui_toolbar.hpp"
#include "ui/ui_tree_view.hpp"
#include "ui/ui_window_frame.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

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
    DropdownItem,
    DropdownColorSwatch,
    DropdownBackdrop,
    DropdownDismiss,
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

struct ExplorerRegions {
    int fbWidth = 0;
    int fbHeight = 0;
    float dpiScale = 1.0f;
    int borderPx = 1;

    UiRect titleBar;
    UiRect addressBar;
    UiRect commandBar;
    UiRect navPane;
    UiRect navSplitter;
    UiRect gridRect;
    UiRect statusBar;

    // Interactive sub-rects populated by computeRegions().
    std::vector<UiRect> tabRects;
    std::vector<UiRect> tabCloseRects;
    UiRect newTabRect;
    UiRect btnMinimize;
    UiRect btnMaximize;
    UiRect btnClose;

    UiRect btnBack;
    UiRect btnForward;
    UiRect btnUp;
    UiRect btnRefresh;
    UiRect addressPill;
    std::vector<UiRect> breadcrumbRects;
    UiRect searchPill;
    UiRect searchClearRect;

    UiToolbarLayout commandToolbar;
    UiDropdownLayout dropdown;

    float navRowHeight = 28.0f;
    float navMaxScrollY = 0.0f;
    const UiScrollbar* navScrollbar = nullptr;
    const UiScrollbar* gridScrollbar = nullptr;

    UiRect statusThumbMinus;
    UiRect statusThumbPlus;
};

constexpr float EXPLORER_SEARCH_PAD_LEFT_DIP = UI_SEARCH_PAD_LEFT_DIP;
constexpr float EXPLORER_SEARCH_PAD_RIGHT_DIP = UI_SEARCH_PAD_RIGHT_DIP;
constexpr float EXPLORER_SEARCH_CARET_MARGIN_DIP = UI_SEARCH_CARET_MARGIN_DIP;

struct ExplorerUiState {
    bool chromeVisible = true;
    bool maximized = false;
    bool focused = true;
    bool captionsVisible = true;
    bool galleryMode = false;
    bool onlineMediaArt = true;
    bool useMoviePosters = false;
    bool hasTmdbApiKey = false;
    bool favoritesOnly = false;
    bool canGoBack = false;
    bool canGoForward = false;
    bool canGoUp = false;
    size_t selectedCount = 0;
    bool canDedupe = false;
    bool hasFolderFavorites = false;
    int sortOrder = 0;  // 0 = Modified, 1 = Name
    bool sortAscending = false;
    int thumbCellSize = 216;
    ExplorerDropdownKind openDropdown = ExplorerDropdownKind::None;
    ExplorerFilterType filterType = ExplorerFilterType::All;
    ExplorerOrientationFilter filterOrient = ExplorerOrientationFilter::Any;
    int filterColor = 0;  // 0 = Any, 1..9 = Red, Orange, Yellow, Green, Cyan, Blue, Purple, Dark, Light
    bool similarReviewActive = false;
    std::string searchQuery;
    bool searchFocused = false;
    size_t searchCaretPos = 0;
    size_t searchSelAnchor = 0;
    bool searchCaretVisible = true;
    int navPaneWidthDip = 232;

    bool hasActiveFilter() const {
        return !searchQuery.empty() ||
               favoritesOnly ||
               filterType != ExplorerFilterType::All ||
               filterOrient != ExplorerOrientationFilter::Any ||
               filterColor != 0 ||
               similarReviewActive;
    }
    float navScrollY = 0.0f;
    bool navScrollbarDragging = false;
    double gridScrollY = 0.0;
    double gridMaxScrollY = 0.0;
    double gridViewportH = 1.0;
    bool gridScrollbarDragging = false;

    std::string activeFolderName;
    std::string statusLeftText;
    std::string statusRightText;

    ExplorerTabModel tabs;
    UiFilePathBreadcrumbModel breadcrumbs;
    std::vector<ExplorerNavRow> navRows;
    std::vector<ExplorerTileCaption> visibleCaptions;
    std::vector<ExplorerTileTvOverlay> visibleTvOverlays;
    std::vector<UiRect> visibleSelectedTiles;  // Get a checkmark when more than one item is selected.

    ExplorerHitResult hovered;
    ExplorerHitResult pressed;

    // Live tab drag (horizontal reorder) feedback.
    int draggingTabIndex = -1;
    float draggingTabOffsetX = 0.0f;
};

// Explicit layout manager for an Explorer window (arranges title bar, address bar,
// command bar, nav sidebar, thumbnail grid, status bar, scrollbars, and active dropdown).
class ExplorerLayout final : public ExplicitLayout {
public:
    ExplorerLayout(
            ExplorerRegions& regions,
            const ExplorerUiState& state,
            UiScrollbar& navScrollbar,
            UiScrollbar& gridScrollbar)
            : regions_(regions)
            , state_(state)
            , navScrollbar_(navScrollbar)
            , gridScrollbar_(gridScrollbar) {}

protected:
    void computeExplicit(const LayoutContext& ctx) override;

private:
    ExplorerRegions& regions_;
    const ExplorerUiState& state_;
    UiScrollbar& navScrollbar_;
    UiScrollbar& gridScrollbar_;
};

// Hit-tests client pixel coordinates against computed Explorer regions.
ExplorerHitResult hitTestExplorerUi(
        const ExplorerRegions& regions,
        const ExplorerUiState& state,
        float clientX, float clientY);

// Maps client pixel coordinates to window chrome hit (for native Win32 drag/resize).
platform::ChromeHit hitTestExplorerWindowChrome(
        const ExplorerRegions& regions,
        const ExplorerUiState& state,
        float clientX, float clientY);

// Builds the single-draw-call Vulkan UI vertex & index buffers for Explorer chrome + captions.
void buildExplorerUiMesh(
        const ExplorerRegions& regions,
        const Theme& theme,
        const ExplorerUiState& state,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices);
