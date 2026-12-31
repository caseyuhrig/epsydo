#pragma once

#include "ui/theme.hpp"
#include "platform/platform.hpp"
#include "ui/ui_breadcrumb_bar.hpp"
#include "ui/ui_font.hpp"
#include "ui/ui_primitives.hpp"
#include "ui/ui_search_box.hpp"
#include "ui/ui_status_bar.hpp"
#include "ui/ui_tab_bar.hpp"
#include "ui/ui_tree_view.hpp"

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

using ExplorerNavRow = UiTreeRow;

struct ExplorerBreadcrumb {
    std::string label;
    std::filesystem::path targetPath;
};

struct ExplorerTileCaption {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    std::string label;
    bool bottomIsLight = false;
};

struct ExplorerTileTvOverlay {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    std::string title;
    std::string subtitleLong;
    std::string subtitleShort;
    bool hasCornerPoster = false;
    bool isSelectedMulti = false;
    bool isStarred = false;
};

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
    NavScrollbarUp,
    NavScrollbarDown,
    NavScrollbar,
    GridScrollbarUp,
    GridScrollbarDown,
    GridScrollbar,
    NavSplitter,
    CaptionDrag,
    GridArea,
};

struct ExplorerHitResult {
    ExplorerActionId action = ExplorerActionId::None;
    int index = -1;       // Tab index, breadcrumb index, or nav row index
    uint64_t nodeId = 0;  // For nav tree rows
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

    struct CmdButton {
        ExplorerActionId action = ExplorerActionId::None;
        std::string label;
        uint32_t fluentIcon = 0;
        UiRect rect;
        bool active = false;
        bool enabled = true;
        bool hasChevron = false;
    };
    std::vector<CmdButton> commandButtons;
    std::vector<float> commandSeparatorsX;

    struct DropdownItem {
        ExplorerMenuAction menuAction = ExplorerMenuAction::None;
        std::string label;
        std::string shortcut;
        UiRect rect;
        bool isSeparator = false;
        bool isColorRow = false;
        bool checked = false;
        bool radio = false;
        bool enabled = true;
    };
    UiRect dropdownRect;
    std::vector<DropdownItem> dropdownItems;
    std::vector<UiRect> dropdownColorRects;

    float navRowHeight = 28.0f;
    float navMaxScrollY = 0.0f;
    UiScrollbar navScrollbar;
    UiRect navScrollbarUp;
    UiRect navScrollbarDown;
    UiRect navScrollbarTrack;
    UiRect navScrollbarThumb;

    UiScrollbar gridScrollbar;
    UiRect gridScrollbarUp;
    UiRect gridScrollbarDown;
    UiRect gridScrollbarTrack;
    UiRect gridScrollbarThumb;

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

    std::vector<ExplorerTabView> tabs;
    std::vector<ExplorerBreadcrumb> breadcrumbs;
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

// Direct arithmetic region computation (no layout manager).
ExplorerRegions computeExplorerRegions(
        int fbWidth, int fbHeight, float dpiScale,
        const Theme& theme,
        const ExplorerUiState& state,
        UiFontAtlas& font);

// Updates only the grid scrollbar rects after thumbnail grid scroll metrics are known,
// avoiding a full second computeExplorerRegions() pass.
void updateExplorerGridScrollbar(ExplorerRegions& regions, const ExplorerUiState& state);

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
