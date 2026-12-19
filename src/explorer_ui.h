#pragma once

#include "explorer_theme.h"
#include "platform.h"
#include "ui_font.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

struct UiRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;

    float width() const { return x1 - x0; }
    float height() const { return y1 - y0; }
    bool valid() const { return x1 > x0 && y1 > y0; }
    bool contains(const float px, const float py) const {
        return px >= x0 && px < x1 && py >= y0 && py < y1;
    }
};

struct UiVertex {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
    float u = 0.0f;
    float v = 0.0f;
    float mode = 0.0f;
    float layer = 0.0f;
    float halfW = 0.0f;
    float halfH = 0.0f;
    float radius = 0.0f;
    float stroke = 0.0f;
};

struct ExplorerTabView {
    std::string title;
    std::filesystem::path directory;
    int iconLayer = -1;
    bool active = false;
};

struct ExplorerNavRow {
    uint64_t nodeId = 0;
    std::string label;
    std::filesystem::path fsPath;
    int depth = 0;
    int iconLayer = -1;
    bool hasChildren = false;
    bool expanded = false;
    bool isPinned = false;
    bool isVirtualLink = false;
    bool selected = false;
};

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
    bool selected = false;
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
    ViewGridUniform,
    ViewGalleryJustified,
    SizeExtraLarge,
    SizeLarge,
    SizeMedium,
    SizeSmall,
    SizeCompact,
    ToggleFilenames,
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
    ToolRecycleSimilarLowerRes,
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
    CmdToggleSort,
    CmdThumbSmaller,
    CmdThumbLarger,
    CmdToggleCaptions,
    CmdToggleFavorites,
    CmdCheckDuplicates,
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
    UiRect navScrollbarUp;
    UiRect navScrollbarDown;
    UiRect navScrollbarTrack;
    UiRect navScrollbarThumb;

    UiRect gridScrollbarUp;
    UiRect gridScrollbarDown;
    UiRect gridScrollbarTrack;
    UiRect gridScrollbarThumb;

    UiRect statusThumbMinus;
    UiRect statusThumbPlus;
};

struct ExplorerUiState {
    bool chromeVisible = true;
    bool maximized = false;
    bool focused = true;
    bool captionsVisible = true;
    bool galleryMode = false;
    bool favoritesOnly = false;
    bool canGoBack = false;
    bool canGoForward = false;
    bool canGoUp = false;
    bool hasSelection = false;
    bool canDedupe = false;
    bool hasFolderFavorites = false;
    int sortOrder = 0;  // 0 = Modified, 1 = Name
    int thumbCellSize = 216;
    ExplorerDropdownKind openDropdown = ExplorerDropdownKind::None;
    ExplorerFilterType filterType = ExplorerFilterType::All;
    ExplorerOrientationFilter filterOrient = ExplorerOrientationFilter::Any;
    int filterColor = 0;  // 0 = Any, 1..9 = Red, Orange, Yellow, Green, Cyan, Blue, Purple, Dark, Light
    bool similarReviewActive = false;
    size_t similarLowerResCount = 0;
    std::string searchQuery;
    bool searchFocused = false;
    size_t searchCaretPos = 0;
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

    ExplorerHitResult hovered;
    ExplorerHitResult pressed;

    // Live tab drag (horizontal reorder) feedback.
    int draggingTabIndex = -1;
    float draggingTabOffsetX = 0.0f;
};

// Direct arithmetic region computation (no layout manager).
ExplorerRegions computeExplorerRegions(
        int fbWidth, int fbHeight, float dpiScale,
        const ExplorerTheme& theme,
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
        const ExplorerTheme& theme,
        const ExplorerUiState& state,
        UiFontAtlas& font,
        std::vector<UiVertex>& outVertices,
        std::vector<uint32_t>& outIndices);
