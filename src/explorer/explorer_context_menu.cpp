#include "explorer/explorer_context_menu.hpp"

#include "core/compressed_file.hpp"
#include "ui/ui_icons.hpp"

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kGlyphOpen = uiIconFluentGlyph(UiIcon::Open);
constexpr uint32_t kGlyphNewTab = uiIconFluentGlyph(UiIcon::Add);
constexpr uint32_t kGlyphNewWindow = uiIconFluentGlyph(UiIcon::NewWindow);
constexpr uint32_t kGlyphFolderOpen = uiIconFluentGlyph(UiIcon::FolderOpen);
constexpr uint32_t kGlyphCopy = uiIconFluentGlyph(UiIcon::Copy);
constexpr uint32_t kGlyphRename = uiIconFluentGlyph(UiIcon::Rename);
constexpr uint32_t kGlyphDelete = uiIconFluentGlyph(UiIcon::Delete);
constexpr uint32_t kGlyphStar = uiIconFluentGlyph(UiIcon::Star);
constexpr uint32_t kGlyphInfo = uiIconFluentGlyph(UiIcon::Info);
constexpr uint32_t kGlyphSort = uiIconFluentGlyph(UiIcon::Sort);
constexpr uint32_t kGlyphView = uiIconFluentGlyph(UiIcon::ViewGrid);
constexpr uint32_t kGlyphArchive = uiIconFluentGlyph(UiIcon::Archive);
constexpr uint32_t kGlyphSendTo = uiIconFluentGlyph(UiIcon::SendTo);
constexpr uint32_t kGlyphSlideshow = uiIconFluentGlyph(UiIcon::Slideshow);
constexpr uint32_t kGlyphTransform = uiIconFluentGlyph(UiIcon::Transform);
constexpr uint32_t kGlyphSize = uiIconFluentGlyph(UiIcon::Resize);
constexpr uint32_t kGlyphRefresh = uiIconFluentGlyph(UiIcon::Refresh);
constexpr uint32_t kGlyphNewFolder = uiIconFluentGlyph(UiIcon::NewFolder);
constexpr uint32_t kGlyphUp = uiIconFluentGlyph(UiIcon::ArrowUp);

UiMenuItem act(
        const ExplorerContextAction a,
        std::string label,
        std::string shortcut = {},
        const uint32_t glyph = 0,
        const bool bold = false,
        const bool enabled = true,
        const bool checked = false,
        const bool radio = false) {
    return UiMenuItem::action(
            static_cast<int>(a), std::move(label), std::move(shortcut), glyph, bold, enabled, checked, radio);
}

ExplorerContextType classifySinglePath(const std::filesystem::path& p, const bool forceFolder) {
    if (forceFolder) return ExplorerContextType::Folder;
    std::error_code ec;
    if (std::filesystem::is_directory(p, ec) && !ec) {
        return ExplorerContextType::Folder;
    }
    switch (file_utils::classifyPath(p)) {
        case file_utils::MediaKind::Image: return ExplorerContextType::Image;
        case file_utils::MediaKind::Archive: return ExplorerContextType::Archive;
        case file_utils::MediaKind::Video: return ExplorerContextType::Video;
        case file_utils::MediaKind::Audio: return ExplorerContextType::Audio;
        case file_utils::MediaKind::Pdf: return ExplorerContextType::Pdf;
        case file_utils::MediaKind::Text: return ExplorerContextType::Text;
        case file_utils::MediaKind::Unknown:
        default: return ExplorerContextType::File;
    }
}

const char* typeNameForTag(const ExplorerContextType t) {
    switch (t) {
        case ExplorerContextType::Empty: return "empty";
        case ExplorerContextType::Folder: return "folder";
        case ExplorerContextType::Image: return "image";
        case ExplorerContextType::Archive: return "archive";
        case ExplorerContextType::Video: return "video";
        case ExplorerContextType::Audio: return "audio";
        case ExplorerContextType::Pdf: return "pdf";
        case ExplorerContextType::Text: return "text";
        case ExplorerContextType::File: return "file";
        case ExplorerContextType::Any:
        default: return "any";
    }
}

UiMenuItem buildSortSubmenu(const ExplorerContextMenuRequest& req) {
    std::vector<UiMenuItem> items;
    items.push_back(act(ExplorerContextAction::SortLastModified, "Last Modified", "", 0, false, true, req.activeSortMode == 0, true));
    items.push_back(act(ExplorerContextAction::SortName, "Name", "", 0, false, true, req.activeSortMode == 1, true));
    items.push_back(UiMenuItem::separator());
    items.push_back(act(ExplorerContextAction::SortAscending, "Ascending", "", 0, false, true, req.sortAscending, true));
    items.push_back(act(ExplorerContextAction::SortDescending, "Descending", "", 0, false, true, !req.sortAscending, true));
    return UiMenuItem::submenuItem("Sort by", std::move(items), kGlyphSort);
}

UiMenuItem buildSendToSubmenu() {
    std::vector<UiMenuItem> items;
    items.push_back(act(ExplorerContextAction::CompressToZip, "Compressed (zip)", "", kGlyphArchive));
    return UiMenuItem::submenuItem("Send to", std::move(items), kGlyphSendTo);
}

UiMenuItem buildDecompressSubmenu(const ExplorerContextMenuRequest& req, const bool isMulti) {
    std::vector<UiMenuItem> items;
    items.push_back(act(ExplorerContextAction::ExtractHere, "Extract Here", "", kGlyphArchive, /*bold=*/false));
    if (!isMulti && !req.selectedPaths.empty()) {
        const std::string folderName = CompressedFile::defaultExtractFolderName(req.selectedPaths[0]);
        items.push_back(act(ExplorerContextAction::ExtractToSubfolder,
                "Extract to \"" + folderName + "/\"", "", kGlyphFolderOpen));
    } else {
        items.push_back(act(ExplorerContextAction::ExtractToSubfolder,
                "Extract Each to Own Folder", "", kGlyphFolderOpen));
    }
    items.push_back(act(ExplorerContextAction::ExtractToPrompt, "Extract to...", "", 0));
    return UiMenuItem::submenuItem("Decompress", std::move(items), kGlyphArchive);
}

void buildFolderSingleMenu(const ExplorerContextMenuRequest& req, std::vector<UiMenuItem>& out) {
    out.push_back(act(ExplorerContextAction::Open, "Open", "", kGlyphOpen, /*bold=*/true));
    out.push_back(act(ExplorerContextAction::OpenInNewTab, "Open in New Tab", "", kGlyphNewTab));
    out.push_back(act(ExplorerContextAction::OpenInNewWindow, "Open in New Window", "", kGlyphNewWindow));
    out.push_back(UiMenuItem::separator());
    if (!req.fromNavOrBreadcrumb) {
        out.push_back(buildSendToSubmenu());
    }
    out.push_back(act(ExplorerContextAction::CopyFilename, "Copy Folder Name", "", kGlyphCopy));
    out.push_back(act(ExplorerContextAction::CopyPath, "Copy Path", "Ctrl+Shift+C", kGlyphCopy));
    out.push_back(act(ExplorerContextAction::OpenInSystemExplorer, "Open in System Explorer", "", kGlyphFolderOpen));
    if (!req.fromNavOrBreadcrumb) {
        out.push_back(UiMenuItem::separator());
        out.push_back(act(ExplorerContextAction::Rename, "Rename...", "F2", kGlyphRename));
        out.push_back(act(ExplorerContextAction::Delete, "Delete", "Del", kGlyphDelete));
    }
}

void buildImageSingleMenu(const ExplorerContextMenuRequest& req, std::vector<UiMenuItem>& out) {
    if (!req.inImageView) {
        out.push_back(act(ExplorerContextAction::Open, "Open", "Enter", kGlyphOpen, /*bold=*/true));
    }
    out.push_back(act(ExplorerContextAction::CopyImage, "Copy Image", "Ctrl+C", kGlyphCopy));
    out.push_back(act(ExplorerContextAction::CopyFilename, "Copy Filename", "", kGlyphCopy));
    out.push_back(act(ExplorerContextAction::CopyPath, "Copy Path", "Ctrl+Shift+C", kGlyphCopy));
    out.push_back(act(ExplorerContextAction::ImageInfo, "Image Info", "I", kGlyphInfo, false, true, req.infoOpen));
    out.push_back(UiMenuItem::separator());

    out.push_back(act(ExplorerContextAction::ToggleFavorite, "Favorite", "Space", kGlyphStar, false, true, req.isFavorite));
    out.push_back(act(ExplorerContextAction::PrevFavorite, "Previous Favorite", "[", 0, false, req.hasFolderFavorites));
    out.push_back(act(ExplorerContextAction::NextFavorite, "Next Favorite", "]", 0, false, req.hasFolderFavorites));
    if (!req.inImageView) {
        out.push_back(act(ExplorerContextAction::FavoritesFilter, "Favorites Only", "F", 0, false,
                req.hasFolderFavorites || req.favoritesFilterActive, req.favoritesFilterActive));
    }
    out.push_back(act(ExplorerContextAction::MoveFavorites, "Move Favorites", "M", 0, false, req.hasFolderFavorites));
    out.push_back(UiMenuItem::separator());

    if (req.inImageView) {
        std::vector<UiMenuItem> sizeItems;
        sizeItems.push_back(act(ExplorerContextAction::SizeFit80, "Fit 80%", "", 0, false, true, req.activeSizeMode == 0, true));
        sizeItems.push_back(act(ExplorerContextAction::SizeFullscreen, "Fullscreen", "", 0, false, true, req.activeSizeMode == 1, true));
        sizeItems.push_back(act(ExplorerContextAction::SizeActual, "Actual Size", "", 0, false, true, req.activeSizeMode == 2, true));
        sizeItems.push_back(UiMenuItem::separator());
        sizeItems.push_back(act(ExplorerContextAction::ResetZoom, "Reset Zoom", "0", 0, false, req.isZoomed));
        out.push_back(UiMenuItem::submenuItem("Size", std::move(sizeItems), kGlyphSize, req.hasFolderImages));

        std::vector<UiMenuItem> transformItems;
        transformItems.push_back(act(ExplorerContextAction::RotateCW, "Rotate Clockwise", "R"));
        transformItems.push_back(act(ExplorerContextAction::RotateCCW, "Rotate Counter-Clockwise", "Shift+R"));
        transformItems.push_back(UiMenuItem::separator());
        transformItems.push_back(act(ExplorerContextAction::FlipHorizontal, "Flip Horizontal", "H"));
        transformItems.push_back(act(ExplorerContextAction::FlipVertical, "Flip Vertical", "V"));
        out.push_back(UiMenuItem::submenuItem("Transform", std::move(transformItems), kGlyphTransform, req.canTransform));

        std::vector<UiMenuItem> slideItems;
        slideItems.push_back(act(ExplorerContextAction::SlideshowToggle,
                req.slideshowActive ? "Stop Slideshow" : "Start Slideshow", "P"));
        slideItems.push_back(UiMenuItem::separator());
        const int iv = req.slideshowIntervalMs;
        slideItems.push_back(act(ExplorerContextAction::SlideshowInterval2s, "2 seconds", "", 0, false, true, iv <= 2500, true));
        slideItems.push_back(act(ExplorerContextAction::SlideshowInterval4s, "4 seconds", "", 0, false, true, iv > 2500 && iv <= 5000, true));
        slideItems.push_back(act(ExplorerContextAction::SlideshowInterval6s, "6 seconds", "", 0, false, true, iv > 5000 && iv <= 8000, true));
        slideItems.push_back(act(ExplorerContextAction::SlideshowInterval10s, "10 seconds", "", 0, false, true, iv > 8000, true));
        slideItems.push_back(UiMenuItem::separator());
        slideItems.push_back(act(ExplorerContextAction::SlideshowShuffle, "Shuffle", "", 0, false, true, req.slideshowShuffle));
        out.push_back(UiMenuItem::submenuItem("Slideshow", std::move(slideItems), kGlyphSlideshow, req.hasFolderImages));

        out.push_back(act(ExplorerContextAction::BlackBackground, "Black Background", "B", 0, false, true, req.blackBackgroundChecked));
        out.push_back(act(ExplorerContextAction::ToggleHud, "Show Info Pill", "Tab", 0, false, true, req.hudPinned));
        if (req.isAnimated) {
            out.push_back(act(ExplorerContextAction::AnimPlayPause,
                    req.animPaused ? "Play Animation" : "Pause Animation", "K"));
        }
        out.push_back(act(ExplorerContextAction::Thumbnails, "Thumbnails", "T", kGlyphView, false, req.hasThumbItems));
        out.push_back(UiMenuItem::separator());
    }

    out.push_back(buildSortSubmenu(req));
    out.push_back(buildSendToSubmenu());
    out.push_back(act(ExplorerContextAction::CheckDuplicates, "Check for Duplicates", "", 0, false, req.canCheckDuplicates));
    out.push_back(act(ExplorerContextAction::OpenInSystemExplorer, "Open in System Explorer", "", kGlyphFolderOpen));
    out.push_back(UiMenuItem::separator());
    out.push_back(act(ExplorerContextAction::Rename, "Rename...", "F2", kGlyphRename));
    out.push_back(act(ExplorerContextAction::Delete, "Delete", "Del", kGlyphDelete));
    if (req.inImageView) {
        out.push_back(UiMenuItem::separator());
        out.push_back(act(ExplorerContextAction::Quit, "Quit", "Esc"));
    }
}

void buildStandardSingleFileMenu(
        const ExplorerContextMenuRequest& req,
        const ExplorerContextType kind,
        std::vector<UiMenuItem>& out) {
    out.push_back(act(ExplorerContextAction::Open, "Open", "Enter", kGlyphOpen, /*bold=*/true));
    if (kind == ExplorerContextType::Archive) {
        out.push_back(buildDecompressSubmenu(req, /*isMulti=*/false));
    }
    out.push_back(UiMenuItem::separator());
    out.push_back(act(ExplorerContextAction::ToggleFavorite, "Favorite", "Space", kGlyphStar, false, true, req.isFavorite));
    out.push_back(buildSendToSubmenu());
    out.push_back(act(ExplorerContextAction::CopyFilename, "Copy Filename", "", kGlyphCopy));
    out.push_back(act(ExplorerContextAction::CopyPath, "Copy Path", "Ctrl+Shift+C", kGlyphCopy));
    out.push_back(act(ExplorerContextAction::OpenInSystemExplorer, "Open in System Explorer", "", kGlyphFolderOpen));
    out.push_back(UiMenuItem::separator());
    out.push_back(act(ExplorerContextAction::Rename, "Rename...", "F2", kGlyphRename));
    out.push_back(act(ExplorerContextAction::Delete, "Delete", "Del", kGlyphDelete));
}

void buildStandardMultiSelectMenu(
        const ExplorerContextMenuRequest& req,
        const ExplorerContextClassification& cls,
        std::vector<UiMenuItem>& out) {
    if (cls.type == ExplorerContextType::Archive) {
        out.push_back(buildDecompressSubmenu(req, /*isMulti=*/true));
        out.push_back(UiMenuItem::separator());
    }
    out.push_back(buildSendToSubmenu());
    out.push_back(act(ExplorerContextAction::CopyFilename, "Copy Filenames", "", kGlyphCopy));
    out.push_back(act(ExplorerContextAction::CopyPath, "Copy Paths", "Ctrl+Shift+C", kGlyphCopy));
    out.push_back(UiMenuItem::separator());
    out.push_back(act(ExplorerContextAction::Delete,
            "Delete " + std::to_string(cls.count) + " Items", "Del", kGlyphDelete));
}

void buildEmptySpaceMenu(const ExplorerContextMenuRequest& req, std::vector<UiMenuItem>& out) {
    std::vector<UiMenuItem> viewItems;
    viewItems.push_back(act(ExplorerContextAction::ViewGridUniform, "Uniform Grid", "G", 0, false, true, !req.galleryMode, true));
    viewItems.push_back(act(ExplorerContextAction::ViewGalleryJustified, "Justified Gallery", "G", 0, false, true, req.galleryMode, true));
    viewItems.push_back(UiMenuItem::separator());
    viewItems.push_back(act(ExplorerContextAction::ToggleFilenames, "Show Filenames", "C", 0, false, true, req.showFilenames));
    viewItems.push_back(act(ExplorerContextAction::ToggleOnlineMediaArt, "Online Artwork", "", 0, false, true, req.onlineMediaArt));
    viewItems.push_back(act(ExplorerContextAction::ToggleMoviePosters, "Use Movie Posters", "", 0, false, true, req.useMoviePosters));
    viewItems.push_back(act(ExplorerContextAction::ToggleMinimalMode, "Minimal Mode", "N", 0, false, true, req.minimalMode));

    out.push_back(UiMenuItem::submenuItem("View", std::move(viewItems), kGlyphView));
    out.push_back(buildSortSubmenu(req));
    out.push_back(UiMenuItem::separator());
    out.push_back(act(ExplorerContextAction::NewFolder, "New Folder", "", kGlyphNewFolder));
    out.push_back(act(ExplorerContextAction::RefreshFolder, "Refresh", "F5", kGlyphRefresh));
    out.push_back(act(ExplorerContextAction::ParentFolder, "Parent Folder", "Backspace", kGlyphUp, false, req.hasParentFolder));
    out.push_back(UiMenuItem::separator());
    out.push_back(act(ExplorerContextAction::OpenInSystemExplorer, "Open in System Explorer", "", kGlyphFolderOpen));
}

}  // namespace

ExplorerContextClassification ExplorerContextMenu::classify(const ExplorerContextMenuRequest& req) {
    ExplorerContextClassification out;
    out.count = req.selectedPaths.size();
    if (out.count == 0) {
        out.type = ExplorerContextType::Empty;
        out.tag = "empty/none";
        return out;
    }
    if (out.count == 1) {
        out.type = classifySinglePath(req.selectedPaths[0], req.singleIsFolder);
        out.tag = std::string(typeNameForTag(out.type)) + "/single";
        return out;
    }

    const ExplorerContextType first = classifySinglePath(req.selectedPaths[0], false);
    bool allSame = true;
    for (size_t i = 1; i < req.selectedPaths.size(); i++) {
        if (classifySinglePath(req.selectedPaths[i], false) != first) {
            allSame = false;
            break;
        }
    }
    out.type = allSame ? first : ExplorerContextType::Any;
    out.tag = std::string(typeNameForTag(out.type)) + "/multi";
    return out;
}

UiMenuModel ExplorerContextMenu::build(const ExplorerContextMenuRequest& req) {
    const ExplorerContextClassification cls = classify(req);
    UiMenuModel model;
    model.footerTag = cls.tag;

    if (cls.count == 0) {
        buildEmptySpaceMenu(req, model.items);
    } else if (cls.count == 1) {
        if (cls.type == ExplorerContextType::Folder) {
            buildFolderSingleMenu(req, model.items);
        } else if (cls.type == ExplorerContextType::Image) {
            buildImageSingleMenu(req, model.items);
        } else {
            buildStandardSingleFileMenu(req, cls.type, model.items);
        }
    } else {
        buildStandardMultiSelectMenu(req, cls, model.items);
    }
    return model;
}
