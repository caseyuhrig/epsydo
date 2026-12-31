#pragma once

#include "core/file_utils.hpp"
#include "ui/ui_menu.hpp"

#include <filesystem>
#include <string>
#include <vector>

enum class ExplorerContextAction : int {
    None = 0,
    Open,
    OpenInNewTab,
    OpenInNewWindow,
    OpenInSystemExplorer,
    CopyFilename,
    CopyPath,
    CopyImage,
    ImageInfo,
    Rename,
    Delete,
    CheckDuplicates,
    ToggleFavorite,
    PrevFavorite,
    NextFavorite,
    FavoritesFilter,
    MoveFavorites,
    Thumbnails,
    ToggleMinimalMode,
    ToggleFilenames,
    ToggleOnlineMediaArt,
    ToggleMoviePosters,
    ViewGridUniform,
    ViewGalleryJustified,
    ParentFolder,
    NewFolder,
    RefreshFolder,
    SizeFit80,
    SizeFullscreen,
    SizeActual,
    ResetZoom,
    RotateCW,
    RotateCCW,
    FlipHorizontal,
    FlipVertical,
    BlackBackground,
    ToggleHud,
    AnimPlayPause,
    SlideshowToggle,
    SlideshowInterval2s,
    SlideshowInterval4s,
    SlideshowInterval6s,
    SlideshowInterval10s,
    SlideshowShuffle,
    SortLastModified,
    SortName,
    SortAscending,
    SortDescending,
    ExtractHere,
    ExtractToSubfolder,
    ExtractToPrompt,
    CompressToZip,
    Quit,
};

enum class ExplorerContextType {
    Empty,
    Folder,
    Image,
    Archive,
    Video,
    Audio,
    Pdf,
    Text,
    File,
    Any,
};

struct ExplorerContextClassification {
    ExplorerContextType type = ExplorerContextType::Empty;
    size_t count = 0;
    std::string tag;  // e.g. "folder/single", "image/single", "archive/single", "folder/multi", "any/multi"
};

struct ExplorerContextMenuRequest {
    // Paths currently targeted by the right-click (0 = empty space, 1 = single item, N > 1 = multi-select).
    std::vector<std::filesystem::path> selectedPaths;
    // Set true when the single target is a folder (or a .lnk shortcut resolving to a folder).
    bool singleIsFolder = false;
    // Set true when right-clicking a nav-tree item or breadcrumb (disables inline Rename/Delete).
    bool fromNavOrBreadcrumb = false;
    // True when right-clicking inside the standalone Image Viewer (not Explorer thumbnail grid).
    bool inImageView = false;

    // Contextual view/window state for checks and enablement.
    bool infoOpen = false;
    bool isFavorite = false;
    bool hasFolderFavorites = false;
    bool favoritesFilterActive = false;
    bool hasThumbItems = false;
    bool hasFolderImages = false;
    bool canCheckDuplicates = false;
    bool minimalMode = false;
    bool showFilenames = true;
    bool galleryMode = false;
    bool onlineMediaArt = true;
    bool useMoviePosters = false;
    bool hasParentFolder = false;
    bool blackBackgroundChecked = false;
    bool isZoomed = false;
    bool canTransform = false;
    bool hudPinned = false;
    bool isAnimated = false;
    bool animPaused = false;
    bool slideshowActive = false;
    int slideshowIntervalMs = 4000;
    bool slideshowShuffle = false;
    int activeSizeMode = 0;  // 0 = Fit80, 1 = Fullscreen, 2 = Actual
    int activeSortMode = 0;  // 0 = LastModified, 1 = Name
    bool sortAscending = false;
};

// Builds type- and selection-count-aware context menus for Explorer View and Image View.
class ExplorerContextMenu {
public:
    static ExplorerContextClassification classify(const ExplorerContextMenuRequest& req);
    static UiMenuModel build(const ExplorerContextMenuRequest& req);
};
