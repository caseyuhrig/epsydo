#include "explorer/command_router.hpp"
#include "explorer/explorer_window.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

bool copyImageToClipboard(GLFWwindow* window, const std::filesystem::path& filePath) {
    LoadedImage image = decodeImageFile(filePath);
    if (image.pixels == nullptr || image.width <= 0 || image.height <= 0) {
        log(image.error);
        return false;
    }
    return platform::copyRgbaImageToClipboard(window, image.pixels, image.width, image.height);
}

}  // namespace

// =============================================================================
// Command queue, shared view shortcuts, Explorer UI actions & context menu
// =============================================================================

bool CommandRouter::handleSharedViewKey(const int key, const int action, const int mods) {
    const bool noMods = (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    const bool ctrlOnly = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;

    if (action == GLFW_PRESS) {
        if (ctrlOnly && key == GLFW_KEY_C) {
            if ((mods & GLFW_MOD_SHIFT) != 0) {
                enqueue(WindowCommandKind::CopyPath);
            } else {
                enqueue(WindowCommandKind::CopyImage);
            }
            return true;
        }
        if (key == GLFW_KEY_F2 && noMods) {
            enqueue(WindowCommandKind::Rename);
            return true;
        }
        if (key == GLFW_KEY_T && noMods) {
            enqueue(WindowCommandKind::ToggleThumbnailMode);
            return true;
        }
        if (key == GLFW_KEY_B && noMods) {
            enqueue(WindowCommandKind::ToggleBlackBackground);
            return true;
        }
        if (key == GLFW_KEY_S && noMods) {
            enqueue(WindowCommandKind::CycleSort);
            return true;
        }
        if (key == GLFW_KEY_SPACE && noMods) {
            enqueue(WindowCommandKind::ToggleFavorite);
            return true;
        }
        if (key == GLFW_KEY_M && noMods) {
            enqueue(WindowCommandKind::MoveFavorites);
            return true;
        }
        if (key == GLFW_KEY_I && noMods) {
            enqueue(WindowCommandKind::ToggleInfo);
            return true;
        }
        if ((key == GLFW_KEY_D || key == GLFW_KEY_DELETE) && noMods) {
            enqueue(WindowCommandKind::Delete);
            return true;
        }
        if (key == GLFW_KEY_TAB && noMods) {
            enqueue(WindowCommandKind::ToggleHud);
            return true;
        }
        if (key == GLFW_KEY_P && noMods) {
            enqueue(WindowCommandKind::ToggleSlideshow);
            return true;
        }
        if ((key == GLFW_KEY_BACKSPACE && noMods) ||
            (key == GLFW_KEY_UP && (mods & GLFW_MOD_ALT) != 0)) {
            enqueue(WindowCommandKind::ParentFolder);
            return true;
        }
        if (key == GLFW_KEY_F11 ||
            ((key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) && (mods & GLFW_MOD_ALT))) {
            enqueue(WindowCommandKind::ToggleFullscreen);
            return true;
        }
    }

    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if (noMods) {
            if (key == GLFW_KEY_RIGHT_BRACKET) {
                enqueue(WindowCommand::withDelta(WindowCommandKind::StepFavorite, 1));
                return true;
            }
            if (key == GLFW_KEY_LEFT_BRACKET) {
                enqueue(WindowCommand::withDelta(WindowCommandKind::StepFavorite, -1));
                return true;
            }
        }
    }
    return false;
}


void CommandRouter::enqueue(WindowCommand cmd) {
    switch (cmd.kind) {
        case WindowCommandKind::ZoomImageAt:
            for (WindowCommand& existing : win_.pendingCommands) {
                if (existing.kind == WindowCommandKind::ZoomImageAt) {
                    existing.doubleArg *= cmd.doubleArg;
                    existing.doubleArg2 = cmd.doubleArg2;
                    existing.doubleArg3 = cmd.doubleArg3;
                    return;
                }
            }
            break;
        case WindowCommandKind::StepAnimFrame:
        case WindowCommandKind::RotateImage:
        case WindowCommandKind::AdjustThumbSize:
        case WindowCommandKind::CycleTab:
        case WindowCommandKind::StepFavorite:
        case WindowCommandKind::StepImage:
            for (WindowCommand& existing : win_.pendingCommands) {
                if (existing.kind == cmd.kind) {
                    existing.intArg += cmd.intArg;
                    return;
                }
            }
            break;
        case WindowCommandKind::ShowContextMenu:
        case WindowCommandKind::DropPath:
            for (WindowCommand& existing : win_.pendingCommands) {
                if (existing.kind == cmd.kind) {
                    existing = std::move(cmd);
                    return;
                }
            }
            break;
        case WindowCommandKind::DisplayChanged:
        case WindowCommandKind::ThemeChanged:
        case WindowCommandKind::RefreshFolder:
        case WindowCommandKind::ResetZoom:
        case WindowCommandKind::OpenSelectedThumb:
            for (const WindowCommand& existing : win_.pendingCommands) {
                if (existing.kind == cmd.kind) {
                    return;
                }
            }
            break;
        default:
            break;
    }
    win_.pendingCommands.push_back(std::move(cmd));
}

std::vector<UiToolbarButtonSpec> CommandRouter::buildToolbarSpecs() const {
    std::vector<UiToolbarButtonSpec> specs;
    auto addBtn = [&](const ExplorerActionId act, const std::string& label, const UiIcon icon,
                      const bool active, const bool enabled, const bool hasChevron = false,
                      const bool alignRight = false) {
        specs.push_back({static_cast<int>(act), label, icon, active, enabled, hasChevron, alignRight, false});
    };
    auto addSep = [&]() {
        UiToolbarButtonSpec sep;
        sep.isSeparator = true;
        specs.push_back(sep);
    };

    const size_t selectedCount = win_.thumbSelection.size();
    const ExplorerDropdownKind openDrop = win_.modals.openDropdown();

    addBtn(ExplorerActionId::CmdNewFolder, "New", UiIcon::Add, false, true);
    addSep();
    addBtn(ExplorerActionId::CmdRename, "Rename", UiIcon::Rename, false, selectedCount == 1);
    addBtn(ExplorerActionId::CmdDelete, "Delete", UiIcon::Delete, false, selectedCount > 0);
    addSep();
    addBtn(ExplorerActionId::CmdSortMenu, "Sort", UiIcon::Sort,
            openDrop == ExplorerDropdownKind::Sort, true, true);
    addBtn(ExplorerActionId::CmdViewMenu, "View", win_.thumbGalleryMode ? UiIcon::ViewGallery : UiIcon::ViewGrid,
            openDrop == ExplorerDropdownKind::View, true, true);
    addBtn(ExplorerActionId::CmdFilterMenu, "Filter", UiIcon::Filter,
            openDrop == ExplorerDropdownKind::Filter ||
            win_.filters.filterType != ExplorerFilterType::All ||
            win_.filters.filterOrient != ExplorerOrientationFilter::Any ||
            win_.filters.filterColor != 0,
            true, true);
    addBtn(ExplorerActionId::CmdToolsMenu, "Tools", UiIcon::Tools,
            openDrop == ExplorerDropdownKind::Tools || win_.filters.similarReviewActive, true, true);
    addBtn(ExplorerActionId::CmdToggleChrome, "Minimal (N)", UiIcon::None, false, true, false, true);
    return specs;
}

std::vector<UiDropdownItem> CommandRouter::buildDropdownItems() const {
    std::vector<UiDropdownItem> items;
    auto pushItem = [&](const ExplorerMenuAction act, const std::string& label,
                        const std::string& shortcut, const bool checked,
                        const bool radio, const bool enabled = true) {
        items.push_back({static_cast<int>(act), label, shortcut, {}, false, false, checked, radio, enabled});
    };
    auto pushSep = [&]() {
        items.push_back({static_cast<int>(ExplorerMenuAction::None), {}, {}, {}, true, false, false, false, false});
    };
    auto pushColorRow = [&]() {
        items.push_back({static_cast<int>(ExplorerMenuAction::None), "Dominant color", {}, {}, false, true, false, false, true});
    };

    const ExplorerDropdownKind openDrop = win_.modals.openDropdown();
    if (openDrop == ExplorerDropdownKind::Sort) {
        const bool byName = (win_.folderIndex.sortOrder() == FolderSortOrder::Name);
        const bool asc = win_.folderIndex.sortAscending();
        pushItem(ExplorerMenuAction::SortLastModified, "Last modified", "S", !byName, true);
        pushItem(ExplorerMenuAction::SortName, "Name", "", byName, true);
        pushSep();
        pushItem(ExplorerMenuAction::SortAscending, "Ascending", "", asc, true);
        pushItem(ExplorerMenuAction::SortDescending, "Descending", "", !asc, true);
    } else if (openDrop == ExplorerDropdownKind::View) {
        const int cellSize = win_.thumbLayout.cellSize;
        const bool hasTmdbKey = (win_.runtime != nullptr) && win_.runtime->mediaArt.hasTmdbApiKey();
        pushItem(ExplorerMenuAction::ViewGridUniform, "Uniform grid", "G", !win_.thumbGalleryMode, true);
        pushItem(ExplorerMenuAction::ViewGalleryJustified, "Justified gallery", "G", win_.thumbGalleryMode, true);
        pushSep();
        pushItem(ExplorerMenuAction::SizeExtraLarge, "Extra large icons", "", cellSize >= 296, true);
        pushItem(ExplorerMenuAction::SizeLarge, "Large icons", "", cellSize >= 236 && cellSize < 296, true);
        pushItem(ExplorerMenuAction::SizeMedium, "Medium icons", "", cellSize >= 180 && cellSize < 236, true);
        pushItem(ExplorerMenuAction::SizeSmall, "Small icons", "", cellSize >= 128 && cellSize < 180, true);
        pushItem(ExplorerMenuAction::SizeCompact, "Compact icons", "", cellSize < 128, true);
        pushSep();
        pushItem(ExplorerMenuAction::ToggleFilenames, "Filenames", "C", win_.thumbCaptionsVisible, false);
        pushItem(ExplorerMenuAction::ToggleOnlineMediaArt, "Online artwork", "", win_.onlineMediaArt, false);
        pushItem(ExplorerMenuAction::ToggleMoviePosters, "Use movie posters", "", win_.useMoviePosters, false);
        pushItem(ExplorerMenuAction::ToggleFavoritesOnly, "Favorites only", "F", win_.filters.favoritesOnly, false);
        pushItem(ExplorerMenuAction::ToggleMinimalMode, "Minimal mode", "N", !win_.explorerChromeVisible, false);
        pushSep();
        pushItem(ExplorerMenuAction::ConfigureTmdbApiKey,
                hasTmdbKey ? "TMDB API key (set)..." : "Set TMDB API key...",
                "", false, false);
    } else if (openDrop == ExplorerDropdownKind::Filter) {
        pushItem(ExplorerMenuAction::FilterTypeAll, "All items", "", win_.filters.filterType == ExplorerFilterType::All, true);
        pushItem(ExplorerMenuAction::FilterTypeImages, "Images only", "", win_.filters.filterType == ExplorerFilterType::Images, true);
        pushItem(ExplorerMenuAction::FilterTypeVideos, "Videos only", "", win_.filters.filterType == ExplorerFilterType::Videos, true);
        pushItem(ExplorerMenuAction::FilterTypeAnimated, "Animated (GIF / WebP)", "", win_.filters.filterType == ExplorerFilterType::Animated, true);
        pushItem(ExplorerMenuAction::FilterTypeFolders, "Folders only", "", win_.filters.filterType == ExplorerFilterType::Folders, true);
        pushSep();
        pushItem(ExplorerMenuAction::FilterOrientAny, "Any orientation", "", win_.filters.filterOrient == ExplorerOrientationFilter::Any, true);
        pushItem(ExplorerMenuAction::FilterOrientLandscape, "Landscape", "", win_.filters.filterOrient == ExplorerOrientationFilter::Landscape, true);
        pushItem(ExplorerMenuAction::FilterOrientPortrait, "Portrait", "", win_.filters.filterOrient == ExplorerOrientationFilter::Portrait, true);
        pushItem(ExplorerMenuAction::FilterOrientSquare, "Square", "", win_.filters.filterOrient == ExplorerOrientationFilter::Square, true);
        pushSep();
        pushColorRow();
        pushSep();
        pushItem(ExplorerMenuAction::FilterClearAll, "Clear all filters", "Esc", false, false, win_.filters.hasActiveFilter());
    } else if (openDrop == ExplorerDropdownKind::Tools) {
        const bool canDedupe = win_.folderIndex.isReady() && win_.folderIndex.imageCount() >= 2;
        const bool hasFolderFavorites = win_.favorites.hasInFolder(win_.activeFolderPath());
        pushItem(ExplorerMenuAction::ToolFindSimilar, "Find visually similar...", "", win_.filters.similarReviewActive, false, canDedupe);
        pushItem(ExplorerMenuAction::ToolExactDuplicates, "Find exact duplicates...", "", false, false, canDedupe);
        pushSep();
        pushItem(ExplorerMenuAction::ToolMoveFavorites, "Move favorites...", "M", false, false, hasFolderFavorites);
    }
    return items;
}

void CommandRouter::handleExplorerDropdownAction(const ExplorerMenuAction act) {
    win_.modals.closeDropdown();
    switch (act) {
        case ExplorerMenuAction::SortLastModified:
            win_.filters.applySortOrder(FolderSortOrder::LastModified);
            break;
        case ExplorerMenuAction::SortName:
            win_.filters.applySortOrder(FolderSortOrder::Name);
            break;
        case ExplorerMenuAction::SortAscending:
            win_.filters.applySortDirection(true);
            break;
        case ExplorerMenuAction::SortDescending:
            win_.filters.applySortDirection(false);
            break;
        case ExplorerMenuAction::ViewGridUniform:
            win_.nav.setThumbGalleryMode(false);
            break;
        case ExplorerMenuAction::ViewGalleryJustified:
            win_.nav.setThumbGalleryMode(true);
            break;
        case ExplorerMenuAction::SizeExtraLarge:
            win_.nav.setThumbCellSizePreset(320);
            break;
        case ExplorerMenuAction::SizeLarge:
            win_.nav.setThumbCellSizePreset(256);
            break;
        case ExplorerMenuAction::SizeMedium:
            win_.nav.setThumbCellSizePreset(216);
            break;
        case ExplorerMenuAction::SizeSmall:
            win_.nav.setThumbCellSizePreset(144);
            break;
        case ExplorerMenuAction::SizeCompact:
            win_.nav.setThumbCellSizePreset(112);
            break;
        case ExplorerMenuAction::ToggleFilenames:
            enqueue(WindowCommandKind::ToggleCaptions);
            break;
        case ExplorerMenuAction::ToggleOnlineMediaArt:
            win_.nav.setOnlineMediaArt(!win_.onlineMediaArt);
            break;
        case ExplorerMenuAction::ToggleMoviePosters:
            win_.nav.setUseMoviePosters(!win_.useMoviePosters);
            break;
        case ExplorerMenuAction::ConfigureTmdbApiKey:
            win_.nav.promptTmdbApiKey();
            break;
        case ExplorerMenuAction::ToggleFavoritesOnly:
            enqueue(WindowCommandKind::ToggleFavoritesFilter);
            break;
        case ExplorerMenuAction::ToggleMinimalMode:
            enqueue(WindowCommandKind::ToggleExplorerChrome);
            break;
        case ExplorerMenuAction::FilterTypeAll:
            win_.filters.filterType = ExplorerFilterType::All;
            win_.filters.similarReviewActive = false;
            win_.filters.applyAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterTypeImages:
            win_.filters.filterType = ExplorerFilterType::Images;
            win_.filters.similarReviewActive = false;
            win_.filters.applyAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterTypeVideos:
            win_.filters.filterType = ExplorerFilterType::Videos;
            win_.filters.similarReviewActive = false;
            win_.filters.applyAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterTypeAnimated:
            win_.filters.filterType = ExplorerFilterType::Animated;
            win_.filters.similarReviewActive = false;
            win_.filters.applyAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterTypeFolders:
            win_.filters.filterType = ExplorerFilterType::Folders;
            win_.filters.similarReviewActive = false;
            win_.filters.applyAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterOrientAny:
            win_.filters.filterOrient = ExplorerOrientationFilter::Any;
            win_.filters.similarReviewActive = false;
            win_.filters.applyAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterOrientLandscape:
            win_.filters.filterOrient = ExplorerOrientationFilter::Landscape;
            win_.filters.similarReviewActive = false;
            win_.filters.ensureOrientationsCachedForFolder();
            win_.filters.applyAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterOrientPortrait:
            win_.filters.filterOrient = ExplorerOrientationFilter::Portrait;
            win_.filters.similarReviewActive = false;
            win_.filters.ensureOrientationsCachedForFolder();
            win_.filters.applyAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterOrientSquare:
            win_.filters.filterOrient = ExplorerOrientationFilter::Square;
            win_.filters.similarReviewActive = false;
            win_.filters.ensureOrientationsCachedForFolder();
            win_.filters.applyAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterClearAll:
            win_.filters.clearAll(true);
            break;
        case ExplorerMenuAction::ToolFindSimilar:
            enqueue(WindowCommandKind::FindSimilar);
            break;
        case ExplorerMenuAction::ToolExactDuplicates:
            enqueue(WindowCommandKind::CheckDuplicates);
            break;
        case ExplorerMenuAction::ToolMoveFavorites:
            enqueue(WindowCommandKind::MoveFavorites);
            break;
        default:
            break;
    }
}

void CommandRouter::handleExplorerAction(const ExplorerHitResult& hit, const bool middleClick) {
    switch (hit.action) {
        case ExplorerActionId::CaptionMinimize:
            win_.windowHost.minimizeWindow();
            break;
        case ExplorerActionId::CaptionMaximize:
            win_.nav.toggleMaximize();
            break;
        case ExplorerActionId::CaptionClose:
            win_.closeRequested = true;
            break;
        case ExplorerActionId::TabSelect:
            if (hit.index >= 0) {
                if (middleClick) win_.nav.closeTab(static_cast<size_t>(hit.index));
                else win_.nav.switchTab(static_cast<size_t>(hit.index));
            }
            break;
        case ExplorerActionId::TabClose:
            if (hit.index >= 0) win_.nav.closeTab(static_cast<size_t>(hit.index));
            break;
        case ExplorerActionId::TabNew:
            win_.nav.openNewTab(platform::userHomeDir());
            break;
        case ExplorerActionId::NavBack:
            win_.nav.navigateBackInTab();
            break;
        case ExplorerActionId::NavForward:
            win_.nav.navigateForwardInTab();
            break;
        case ExplorerActionId::NavUp:
            win_.nav.navigateToParentFolder();
            break;
        case ExplorerActionId::NavRefresh:
            enqueue(WindowCommandKind::RefreshFolder);
            break;
        case ExplorerActionId::BreadcrumbClick:
            if (hit.index >= 0 && static_cast<size_t>(hit.index) < win_.breadcrumbs.segmentCount()) {
                const std::filesystem::path& target = win_.breadcrumbs.targetPath(static_cast<size_t>(hit.index));
                if (middleClick) win_.nav.openNewTab(target);
                else win_.nav.navigateDirectory(target, std::nullopt, true);
            }
            break;
        case ExplorerActionId::CmdNewFolder: {
            const std::filesystem::path dir = win_.activeFolderPath();
            if (!dir.empty()) {
                if (const auto created = platform::createNewSubfolder(dir)) {
                    win_.filters.clearAll(/*refresh=*/false);
                    if (win_.folderIndex.directory().empty()) {
                        win_.folderIndex.setDirectory(dir);
                    } else {
                        win_.folderIndex.refresh(std::nullopt);
                    }
                    win_.folderWatcher.clearPending();
                    win_.filters.syncThumbFilesFromFolderIndex(*created, 0);
                    win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
                    win_.thumbQueueDirty = true;
                    win_.thumbGridDirty = true;
                    win_.starDirty = true;
                    win_.uiDirty = true;
                    win_.needsRender = true;
                } else {
                    win_.modals.showToast("Create Folder Failed", "Could not create a new subfolder here.", ModalTone::Danger, 2800);
                }
            }
            break;
        }
        case ExplorerActionId::CmdRename:
            enqueue(WindowCommandKind::Rename);
            break;
        case ExplorerActionId::CmdDelete:
            win_.modals.closeDropdown();
            enqueue(WindowCommandKind::Delete);
            break;
        case ExplorerActionId::CmdSortMenu:
            win_.modals.setOpenDropdown(win_.modals.openDropdown() == ExplorerDropdownKind::Sort
                    ? ExplorerDropdownKind::None : ExplorerDropdownKind::Sort);
            break;
        case ExplorerActionId::CmdViewMenu:
            win_.modals.setOpenDropdown(win_.modals.openDropdown() == ExplorerDropdownKind::View
                    ? ExplorerDropdownKind::None : ExplorerDropdownKind::View);
            break;
        case ExplorerActionId::CmdFilterMenu:
            win_.modals.setOpenDropdown(win_.modals.openDropdown() == ExplorerDropdownKind::Filter
                    ? ExplorerDropdownKind::None : ExplorerDropdownKind::Filter);
            break;
        case ExplorerActionId::CmdToolsMenu:
            win_.modals.setOpenDropdown(win_.modals.openDropdown() == ExplorerDropdownKind::Tools
                    ? ExplorerDropdownKind::None : ExplorerDropdownKind::Tools);
            break;
        case ExplorerActionId::CmdThumbSmaller:
            enqueue(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, -24));
            break;
        case ExplorerActionId::CmdThumbLarger:
            enqueue(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, 24));
            break;
        case ExplorerActionId::CmdToggleChrome:
            enqueue(WindowCommandKind::ToggleExplorerChrome);
            break;
        case ExplorerActionId::NavTreeToggleExpand:
        case ExplorerActionId::NavTreeActivate: {
            NavTreeItem* item = win_.nav.findNavTreeItem(win_.navRoots, hit.nodeId);
            if (item == nullptr) break;
            if (item->node.isPinned && !item->node.fsPath.empty()) {
                const std::filesystem::path cleanDir = resolveFullPath(stripTrailingSeparators(item->node.fsPath));
                std::error_code statusEc;
                const std::filesystem::file_status st = std::filesystem::status(cleanDir, statusEc);
                if (statusEc == std::errc::permission_denied) {
                    app_log::logWarn("Cannot access pinned folder \"" + item->node.label + "\": " +
                            utf8FromPath(cleanDir) + " (" + statusEc.message() + ")");
                    win_.modals.showToast("Folder Unavailable",
                            "Access denied for \"" + item->node.label + "\".",
                            ModalTone::Danger, 3000);
                    break;
                }
                const bool targetExists = !statusEc && std::filesystem::exists(st);
                if (!targetExists) {
                    win_.modals.promptRemoveMissingPinnedNavLink(item->node);
                    break;
                }
            }
            const bool wantToggle = (hit.action == ExplorerActionId::NavTreeToggleExpand) ||
                    (item->node.isVirtualLink && item->node.hasChildren);
            if (wantToggle) {
                if (!item->childrenLoaded) {
                    std::vector<platform::NavNode> kids = platform::loadChildNavNodes(item->node);
                    item->childrenLoaded = true;
                    item->children.clear();
                    item->children.reserve(kids.size());
                    for (platform::NavNode& k : kids) {
                        NavTreeItem child;
                        child.node = std::move(k);
                        child.depth = item->depth + 1;
                        win_.getOrLoadNavIconLayer(child.node);
                        item->children.push_back(std::move(child));
                    }
                    if (item->children.empty()) {
                        item->node.hasChildren = false;
                        win_.navRowsCacheDirty = true;
                    }
                }
                if (!item->children.empty()) {
                    item->expanded = !item->expanded;
                    win_.navRowsCacheDirty = true;
                } else if (item->node.isVirtualLink) {
                    platform::activateVirtualNavNode(item->node);
                }
                win_.uiDirty = true;
                win_.needsRender = true;
            } else if (!item->node.fsPath.empty()) {
                if (middleClick) win_.nav.openNewTab(item->node.fsPath);
                else win_.nav.navigateDirectory(item->node.fsPath, std::nullopt, true);
            } else if (item->node.isVirtualLink) {
                platform::activateVirtualNavNode(item->node);
            }
            break;
        }
        default:
            break;
    }
}

void CommandRouter::handleDroppedPath(const std::filesystem::path& droppedPath) {
    std::filesystem::path clean = stripTrailingSeparators(droppedPath);
    log("Dropped path: " + utf8FromPath(clean));
    std::error_code ec;
    if (!std::filesystem::exists(clean, ec) || ec) {
        showUserMessage("Path does not exist: " + utf8FromPath(droppedPath), true);
        return;
    }
    const platform::ShellShortcutInfo lnk = platform::resolveShellShortcut(clean);
    if (lnk.isShortcut && !lnk.hasArguments && lnk.targetExists &&
        (lnk.targetIsDirectory || FolderIndex::isSupportedImageExtension(lnk.targetPath))) {
        clean = lnk.targetPath;
    }
    if (std::filesystem::is_directory(clean, ec) && !ec) {
        win_.nav.openDirectoryInThumbnails(clean);
        return;
    }
    std::error_code sizeEc;
    if (std::filesystem::file_size(clean, sizeEc) == 0 && !sizeEc) {
        showUserMessage("Image file is empty: " + utf8FromPath(clean), true);
        return;
    }
    if (!win_.imageView.loadImage(clean, !win_.fullscreen, true)) {
        showUserMessage("Could not open image: " + utf8FromPath(clean), true);
    }
}

void CommandRouter::processPending() {
    if (win_.pendingCommands.empty()) return;
    std::vector<WindowCommand> batch;
    batch.swap(win_.pendingCommands);
    for (const WindowCommand& cmd : batch) {
        if (win_.closeRequested) break;
        switch (cmd.kind) {
            case WindowCommandKind::ShowContextMenu:
                showContextMenu(cmd.intArg, cmd.intArg2);
                break;
            case WindowCommandKind::CopyImage: {
                const std::filesystem::path imgPath = win_.activeContextFilePath();
                const std::filesystem::path itemPath = win_.activeContextPath();
                if (!imgPath.empty() && FolderIndex::isSupportedImageExtension(imgPath)) {
                    if (copyImageToClipboard(win_.activeWindow(), imgPath)) {
                        win_.modals.showToast("Copied Image", utf8FromPath(imgPath.filename()), ModalTone::Positive, 2000);
                    } else {
                        win_.modals.showToast("Copy Failed", "Could not decode " + utf8FromPath(imgPath.filename()), ModalTone::Danger, 2800);
                    }
                } else if (!itemPath.empty()) {
                    const std::string fname = utf8FromPath(resolveFullPath(itemPath).filename());
                    if (platform::copyTextToClipboard(win_.activeWindow(), fname)) {
                        win_.modals.showToast("Copied Filename", fname, ModalTone::Positive, 2000);
                    }
                }
                break;
            }
            case WindowCommandKind::CopyPath: {
                const std::filesystem::path itemPath = win_.activeContextPath();
                if (!itemPath.empty()) {
                    const std::string full = utf8FromPath(resolveFullPath(itemPath));
                    if (platform::copyTextToClipboard(win_.activeWindow(), full)) {
                        win_.modals.showToast("Copied Path", utf8FromPath(resolveFullPath(itemPath).filename()), ModalTone::Positive, 2000);
                    }
                }
                break;
            }
            case WindowCommandKind::Rename:
                win_.fileOps.renameCurrentFile();
                break;
            case WindowCommandKind::ToggleThumbnailMode:
                if (win_.thumbnailMode) {
                    win_.nav.exitThumbnailModeAndOpenSelected(true);
                } else {
                    win_.nav.enterThumbnailMode();
                }
                break;
            case WindowCommandKind::ParentFolder:
                win_.nav.navigateToParentFolder();
                break;
            case WindowCommandKind::CycleSort:
                win_.filters.cycleSortOrder();
                break;
            case WindowCommandKind::ToggleFavorite:
                win_.favorites.toggleFavorite();
                break;
            case WindowCommandKind::ToggleFavoritesFilter:
                win_.filters.toggleFavoritesFilter();
                break;
            case WindowCommandKind::MoveFavorites:
                win_.batchOps.moveFavorites();
                break;
            case WindowCommandKind::CheckDuplicates:
                win_.batchOps.checkForDuplicates();
                break;
            case WindowCommandKind::FindSimilar:
                win_.batchOps.checkForSimilarImages();
                break;
            case WindowCommandKind::ToggleInfo:
                win_.toggleMetadataWindow();
                break;
            case WindowCommandKind::Delete:
                win_.fileOps.deleteCurrentImage();
                break;
            case WindowCommandKind::ToggleHud:
                win_.imageView.toggleHudPinned();
                break;
            case WindowCommandKind::ToggleSlideshow:
                win_.imageView.toggleSlideshow();
                break;
            case WindowCommandKind::ToggleAnimPause:
                win_.imageView.toggleAnimPause();
                break;
            case WindowCommandKind::StepAnimFrame:
                if (cmd.intArg != 0) win_.imageView.stepAnimationFrame(cmd.intArg);
                break;
            case WindowCommandKind::ResetZoom:
                win_.imageView.resetZoom();
                break;
            case WindowCommandKind::RotateImage:
                if (cmd.intArg != 0) win_.imageView.rotate(cmd.intArg);
                break;
            case WindowCommandKind::FlipH:
                win_.imageView.flip(true);
                break;
            case WindowCommandKind::FlipV:
                win_.imageView.flip(false);
                break;
            case WindowCommandKind::ZoomImageAt:
                win_.imageView.zoomAt(cmd.doubleArg, cmd.doubleArg2, cmd.doubleArg3);
                break;
            case WindowCommandKind::AdjustThumbSize:
                if (cmd.intArg != 0) win_.thumbGrid.adjustCellSize(cmd.intArg);
                break;
            case WindowCommandKind::OpenSelectedThumb:
                win_.nav.exitThumbnailModeAndOpenSelected();
                break;
            case WindowCommandKind::ToggleFullscreen:
                win_.imageView.cycleViewSizeMode();
                break;
            case WindowCommandKind::ToggleBlackBackground:
                win_.imageView.toggleBlackBackground();
                break;
            case WindowCommandKind::DisplayChanged:
                win_.handleDisplayChanged();
                break;
            case WindowCommandKind::ThemeChanged:
                win_.refreshSystemTheme();
                break;
            case WindowCommandKind::ToggleMaximize:
                win_.nav.toggleMaximize();
                break;
            case WindowCommandKind::ToggleExplorerChrome:
                win_.nav.toggleChrome();
                break;
            case WindowCommandKind::ToggleCaptions:
                win_.nav.toggleThumbCaptions();
                break;
            case WindowCommandKind::ToggleGalleryMode:
                win_.nav.setThumbGalleryMode(!win_.thumbGalleryMode);
                break;
            case WindowCommandKind::NewTab:
                win_.nav.openNewTab(platform::userHomeDir());
                break;
            case WindowCommandKind::CloseTab:
                win_.nav.closeTab(win_.activeTabIndex);
                break;
            case WindowCommandKind::CycleTab:
                if (cmd.intArg != 0 && win_.explorerTabs.size() > 1) {
                    const ptrdiff_t n = static_cast<ptrdiff_t>(win_.explorerTabs.size());
                    ptrdiff_t next = (static_cast<ptrdiff_t>(win_.activeTabIndex) + cmd.intArg) % n;
                    if (next < 0) next += n;
                    win_.nav.switchTab(static_cast<size_t>(next));
                }
                break;
            case WindowCommandKind::NavBack:
                win_.nav.navigateBackInTab();
                break;
            case WindowCommandKind::NavForward:
                win_.nav.navigateForwardInTab();
                break;
            case WindowCommandKind::RefreshFolder:
                win_.nav.refreshCurrentFolder();
                break;
            case WindowCommandKind::DropPath:
                if (!cmd.pathArg.empty()) handleDroppedPath(cmd.pathArg);
                break;
            case WindowCommandKind::StepFavorite:
                if (cmd.intArg != 0) win_.imageView.navigateFavorite(cmd.intArg);
                break;
            case WindowCommandKind::StepImage:
                if (!win_.thumbnailMode && cmd.intArg != 0) {
                    win_.imageView.navigateFolder(cmd.intArg);
                    if (win_.slideshow.isActive()) {
                        win_.slideshow.resetTimer();
                    }
                }
                break;
        }
    }
}


void CommandRouter::showContextMenu(const int screenX, const int screenY) {
    if (win_.modals.isTransferInProgress() || win_.modals.isActive() || win_.activeWindow() == nullptr) return;
    win_.thumbGrid.stopVideoPreview();
    win_.modals.closeDropdown();
    win_.modals.closeContextMenu();
    win_.favorites.reloadIfChanged();

    int clientX = 0;
    int clientY = 0;
    if (!win_.windowHost.screenToClient(win_.surface.activeSlot, screenX, screenY, clientX, clientY)) {
        return;
    }

    ExplorerContextMenuRequest req;
    req.inImageView = !win_.thumbnailMode;
    std::filesystem::path folderTarget;

    if (win_.thumbnailMode) {
        const ExplorerHitResult uiHit = win_.hitTestUi(static_cast<float>(clientX), static_cast<float>(clientY));
        if (uiHit.action == ExplorerActionId::NavTreeActivate ||
            uiHit.action == ExplorerActionId::NavTreeToggleExpand) {
            if (const NavTreeItem* navItem = win_.nav.findNavTreeItem(win_.navRoots, uiHit.nodeId);
                navItem != nullptr && !navItem->node.fsPath.empty()) {
                std::error_code dirEc;
                if (std::filesystem::is_directory(navItem->node.fsPath, dirEc) && !dirEc) {
                    req.selectedPaths.push_back(navItem->node.fsPath);
                    req.singleIsFolder = true;
                    req.fromNavOrBreadcrumb = true;
                    folderTarget = navItem->node.fsPath;
                }
            }
            if (req.selectedPaths.empty()) return;
        } else if (uiHit.action == ExplorerActionId::BreadcrumbClick &&
                   uiHit.index >= 0 &&
                   static_cast<size_t>(uiHit.index) < win_.breadcrumbs.segmentCount()) {
            const std::filesystem::path& crumbPath =
                    win_.breadcrumbs.targetPath(static_cast<size_t>(uiHit.index));
            std::error_code dirEc;
            if (!crumbPath.empty() && std::filesystem::is_directory(crumbPath, dirEc) && !dirEc) {
                req.selectedPaths.push_back(crumbPath);
                req.singleIsFolder = true;
                req.fromNavOrBreadcrumb = true;
                folderTarget = crumbPath;
            }
        } else {
            const int hit = win_.thumbGrid.hitTest(clientX, clientY);
            if (hit >= 0 && static_cast<size_t>(hit) < win_.thumbFiles.size()) {
                const size_t hitIdx = static_cast<size_t>(hit);
                win_.thumbGrid.selectIndex(hitIdx, false,
                        win_.thumbSelection.contains(win_.thumbFiles[hitIdx]) ? SelectMode::FocusOnly : SelectMode::Only);

                if (win_.thumbSelection.size() > 1) {
                    req.selectedPaths.reserve(win_.thumbSelection.size());
                    for (const std::filesystem::path& p : win_.thumbFiles) {
                        if (win_.thumbSelection.contains(p)) {
                            req.selectedPaths.push_back(p);
                        }
                    }
                } else {
                    req.selectedPaths.push_back(win_.thumbFiles[hitIdx]);
                    if (win_.isThumbDirectory(hitIdx)) {
                        req.singleIsFolder = true;
                        folderTarget = win_.thumbFiles[hitIdx];
                    } else {
                        const platform::ShellShortcutInfo lnk = platform::resolveShellShortcut(win_.thumbFiles[hitIdx]);
                        if (lnk.isShortcut && !lnk.hasArguments && lnk.targetExists && lnk.targetIsDirectory) {
                            req.singleIsFolder = true;
                            folderTarget = lnk.targetPath;
                        }
                    }
                }
            }
        }
    } else {
        const std::filesystem::path curTarget = win_.activeContextPath();
        if (!curTarget.empty()) {
            req.selectedPaths.push_back(curTarget);
        }
    }

    const std::filesystem::path singleFile =
            (req.selectedPaths.size() == 1 && !req.singleIsFolder) ? req.selectedPaths[0] : std::filesystem::path{};

    req.infoOpen = win_.windowHost.isMetadataWindowOpen();
    req.isFavorite = !singleFile.empty() && win_.favorites.contains(singleFile);
    req.hasFolderFavorites = win_.favorites.hasInFolder();
    req.favoritesFilterActive = win_.filters.favoritesOnly;
    req.hasThumbItems = !win_.showingEmptyMessage &&
            (win_.folderIndex.imageCount() > 0 || !win_.folderIndex.allDirectories().empty());
    req.hasFolderImages = !win_.showingEmptyMessage && win_.folderIndex.imageCount() > 0;
    req.canCheckDuplicates = !win_.showingEmptyMessage && win_.folderIndex.imageCount() >= 2;
    req.minimalMode = !win_.explorerChromeVisible;
    req.showFilenames = win_.thumbCaptionsVisible;
    req.galleryMode = win_.thumbGalleryMode;
    req.onlineMediaArt = win_.onlineMediaArt;
    req.useMoviePosters = win_.useMoviePosters;
    req.hasParentFolder = win_.hasParentFolder();
    req.blackBackgroundChecked = win_.blackBackground;
    req.isZoomed = !win_.thumbnailMode && !win_.showingEmptyMessage && win_.hasLoadedImage && std::abs(win_.zoomLevel - 1.0) > 0.01;
    req.canTransform = !win_.thumbnailMode && !win_.showingEmptyMessage && win_.hasLoadedImage;
    req.hudPinned = win_.overlays.hud.isPinned();
    req.isAnimated = win_.animPlayer.isAnimated();
    req.animPaused = win_.animPlayer.isPaused();
    req.slideshowActive = win_.slideshow.isActive();
    req.slideshowIntervalMs = win_.slideshow.intervalMs();
    req.slideshowShuffle = win_.slideshow.isShuffled();
    req.activeSizeMode = (win_.viewSizeMode == ViewSizeMode::Fullscreen)
            ? 1
            : (win_.viewSizeMode == ViewSizeMode::Actual ? 2 : 0);
    req.activeSortMode = (win_.folderIndex.sortOrder() == FolderSortOrder::LastModified) ? 0 : 1;
    req.sortAscending = win_.folderIndex.sortAscending();

    UiMenuModel model = ExplorerContextMenu::build(req);
    if (model.items.empty()) return;

    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    win_.modals.contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    const float anchorX = static_cast<float>(clientX - uiOffX);
    const float anchorY = static_cast<float>(clientY - uiOffY);

    win_.renderer.ensureUiResourcesInitialized();
    win_.overlays.contextMenu.open(
            std::move(model),
            anchorX,
            anchorY,
            std::move(req.selectedPaths),
            std::move(folderTarget),
            req.singleIsFolder,
            req.fromNavOrBreadcrumb);
    win_.overlays.contextMenu.layout(uiW, uiH, win_.currentDpiScale(), win_.uiFontForWindow());
    win_.resetCursorIdle(true);
    win_.windowHost.setCursorShape(win_.surface.activeSlot, platform::CursorShape::Arrow);
    win_.uiDirty = true;
    win_.needsRender = true;
}

void CommandRouter::executeContextMenuAction(const ExplorerContextAction act) {
    const std::vector<std::filesystem::path> targetPaths = win_.overlays.contextMenu.targetPaths();
    const std::filesystem::path folderTarget = win_.overlays.contextMenu.folderTarget();
    const bool singleIsFolder = win_.overlays.contextMenu.singleIsFolder();
    const bool fromNavOrBreadcrumb = win_.overlays.contextMenu.fromNavOrBreadcrumb();
    win_.modals.closeContextMenu();

    switch (act) {
        case ExplorerContextAction::Open:
            if (targetPaths.size() == 1) {
                if (singleIsFolder) {
                    const std::filesystem::path dest = !folderTarget.empty() ? folderTarget : targetPaths[0];
                    win_.nav.navigateDirectory(dest, std::nullopt, true);
                } else if (win_.thumbnailMode) {
                    win_.nav.exitThumbnailModeAndOpenSelected();
                }
            }
            break;
        case ExplorerContextAction::OpenInNewTab:
            if (!folderTarget.empty()) {
                win_.nav.openNewTab(folderTarget);
            }
            break;
        case ExplorerContextAction::OpenInNewWindow:
            if (!folderTarget.empty()) {
                win_.nav.openFolderInNewWindow(folderTarget);
            }
            break;
        case ExplorerContextAction::OpenInSystemExplorer:
            if (!targetPaths.empty()) {
                platform::revealInFileManager(targetPaths[0]);
            } else if (!win_.activeFolderPath().empty()) {
                platform::revealInFileManager(win_.activeFolderPath());
            }
            break;
        case ExplorerContextAction::CopyFilename:
            if (!targetPaths.empty()) {
                std::string joined;
                for (size_t i = 0; i < targetPaths.size(); ++i) {
                    const std::filesystem::path full = resolveFullPath(targetPaths[i]);
                    std::string name = utf8FromPath(full.filename());
                    if (name.empty()) name = utf8FromPath(full);
                    if (i > 0) joined += "\n";
                    joined += name;
                }
                if (platform::copyTextToClipboard(win_.activeWindow(), joined)) {
                    const std::string title = targetPaths.size() == 1
                            ? (singleIsFolder ? "Copied Folder Name" : "Copied Filename")
                            : "Copied Filenames";
                    const std::string sub = targetPaths.size() == 1
                            ? joined
                            : (std::to_string(targetPaths.size()) + " names copied");
                    win_.modals.showToast(title, sub, ModalTone::Positive, 2000);
                }
            }
            break;
        case ExplorerContextAction::CopyPath:
            if (!targetPaths.empty()) {
                std::string joined;
                for (size_t i = 0; i < targetPaths.size(); ++i) {
                    if (i > 0) joined += "\n";
                    joined += utf8FromPath(resolveFullPath(targetPaths[i]));
                }
                if (platform::copyTextToClipboard(win_.activeWindow(), joined)) {
                    const std::string title = (targetPaths.size() == 1) ? "Copied Path" : "Copied Paths";
                    std::string sub;
                    if (targetPaths.size() == 1) {
                        const std::filesystem::path full = resolveFullPath(targetPaths[0]);
                        sub = utf8FromPath(full.filename());
                        if (sub.empty()) sub = joined;
                    } else {
                        sub = std::to_string(targetPaths.size()) + " paths copied";
                    }
                    win_.modals.showToast(title, sub, ModalTone::Positive, 2000);
                }
            }
            break;
        case ExplorerContextAction::CopyImage:
            if (targetPaths.size() == 1 && !singleIsFolder &&
                FolderIndex::isSupportedImageExtension(targetPaths[0])) {
                if (copyImageToClipboard(win_.activeWindow(), targetPaths[0])) {
                    win_.modals.showToast("Copied Image", utf8FromPath(targetPaths[0].filename()), ModalTone::Positive, 2000);
                } else {
                    win_.modals.showToast("Copy Failed", "Could not decode " + utf8FromPath(targetPaths[0].filename()),
                            ModalTone::Danger, 2800);
                }
            }
            break;
        case ExplorerContextAction::ImageInfo:
            win_.toggleMetadataWindow();
            break;
        case ExplorerContextAction::Rename:
            if (!fromNavOrBreadcrumb) win_.fileOps.renameCurrentFile();
            break;
        case ExplorerContextAction::Delete:
            if (!fromNavOrBreadcrumb) win_.fileOps.deleteCurrentImage();
            break;
        case ExplorerContextAction::CheckDuplicates:
            win_.batchOps.checkForDuplicates();
            break;
        case ExplorerContextAction::ToggleFavorite:
            win_.favorites.toggleFavorite();
            break;
        case ExplorerContextAction::PrevFavorite:
            win_.imageView.navigateFavorite(-1);
            break;
        case ExplorerContextAction::NextFavorite:
            win_.imageView.navigateFavorite(1);
            break;
        case ExplorerContextAction::FavoritesFilter:
            win_.filters.toggleFavoritesFilter();
            break;
        case ExplorerContextAction::MoveFavorites:
            win_.batchOps.moveFavorites();
            break;
        case ExplorerContextAction::Thumbnails:
            if (win_.thumbnailMode) {
                win_.nav.exitThumbnailModeAndOpenSelected(true);
            } else {
                win_.nav.enterThumbnailMode();
            }
            break;
        case ExplorerContextAction::ToggleMinimalMode:
            win_.nav.toggleChrome();
            break;
        case ExplorerContextAction::ToggleFilenames:
            win_.nav.toggleThumbCaptions();
            break;
        case ExplorerContextAction::ToggleOnlineMediaArt:
            win_.nav.setOnlineMediaArt(!win_.onlineMediaArt);
            break;
        case ExplorerContextAction::ToggleMoviePosters:
            win_.nav.setUseMoviePosters(!win_.useMoviePosters);
            break;
        case ExplorerContextAction::ViewGridUniform:
            win_.nav.setThumbGalleryMode(false);
            break;
        case ExplorerContextAction::ViewGalleryJustified:
            win_.nav.setThumbGalleryMode(true);
            break;
        case ExplorerContextAction::ParentFolder:
            win_.nav.navigateToParentFolder();
            break;
        case ExplorerContextAction::NewFolder: {
            const std::filesystem::path dir = win_.activeFolderPath();
            if (!dir.empty()) {
                if (const auto created = platform::createNewSubfolder(dir)) {
                    win_.filters.clearAll(/*refresh=*/false);
                    if (win_.folderIndex.directory().empty()) {
                        win_.folderIndex.setDirectory(dir);
                    } else {
                        win_.folderIndex.refresh(std::nullopt);
                    }
                    win_.folderWatcher.clearPending();
                    win_.filters.syncThumbFilesFromFolderIndex(*created, 0);
                    win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
                    win_.thumbQueueDirty = true;
                    win_.thumbGridDirty = true;
                    win_.starDirty = true;
                    win_.uiDirty = true;
                    win_.needsRender = true;
                } else {
                    win_.modals.showToast("Create Folder Failed", "Could not create a new subfolder here.", ModalTone::Danger, 2800);
                }
            }
            break;
        }
        case ExplorerContextAction::RefreshFolder:
            win_.nav.refreshCurrentFolder();
            break;
        case ExplorerContextAction::SizeFit80:
            win_.imageView.setViewSizeMode(ViewSizeMode::Fit80);
            break;
        case ExplorerContextAction::SizeFullscreen:
            win_.imageView.setViewSizeMode(ViewSizeMode::Fullscreen);
            break;
        case ExplorerContextAction::SizeActual:
            win_.imageView.setViewSizeMode(ViewSizeMode::Actual);
            break;
        case ExplorerContextAction::ResetZoom:
            win_.imageView.resetZoom();
            break;
        case ExplorerContextAction::RotateCW:
            win_.imageView.rotate(1);
            break;
        case ExplorerContextAction::RotateCCW:
            win_.imageView.rotate(-1);
            break;
        case ExplorerContextAction::FlipHorizontal:
            win_.imageView.flip(true);
            break;
        case ExplorerContextAction::FlipVertical:
            win_.imageView.flip(false);
            break;
        case ExplorerContextAction::BlackBackground:
            win_.imageView.toggleBlackBackground();
            break;
        case ExplorerContextAction::ToggleHud:
            win_.imageView.toggleHudPinned();
            break;
        case ExplorerContextAction::AnimPlayPause:
            win_.imageView.toggleAnimPause();
            break;
        case ExplorerContextAction::SlideshowToggle:
            win_.imageView.toggleSlideshow();
            break;
        case ExplorerContextAction::SlideshowInterval2s:
            win_.imageView.setSlideshowInterval(2000);
            break;
        case ExplorerContextAction::SlideshowInterval4s:
            win_.imageView.setSlideshowInterval(4000);
            break;
        case ExplorerContextAction::SlideshowInterval6s:
            win_.imageView.setSlideshowInterval(6000);
            break;
        case ExplorerContextAction::SlideshowInterval10s:
            win_.imageView.setSlideshowInterval(10000);
            break;
        case ExplorerContextAction::SlideshowShuffle:
            win_.imageView.toggleSlideshowShuffle();
            break;
        case ExplorerContextAction::SortLastModified:
            win_.filters.applySortOrder(FolderSortOrder::LastModified);
            break;
        case ExplorerContextAction::SortName:
            win_.filters.applySortOrder(FolderSortOrder::Name);
            break;
        case ExplorerContextAction::SortAscending:
            win_.filters.applySortDirection(true);
            break;
        case ExplorerContextAction::SortDescending:
            win_.filters.applySortDirection(false);
            break;
        case ExplorerContextAction::ExtractHere:
            win_.batchOps.extractArchives(targetPaths, 0);
            break;
        case ExplorerContextAction::ExtractToSubfolder:
            win_.batchOps.extractArchives(targetPaths, 1);
            break;
        case ExplorerContextAction::ExtractToPrompt:
            win_.batchOps.extractArchives(targetPaths, 2);
            break;
        case ExplorerContextAction::CompressToZip:
            win_.batchOps.compressPathsToZip(targetPaths);
            break;
        case ExplorerContextAction::Quit:
            win_.closeRequested = true;
            break;
        case ExplorerContextAction::None:
            break;
    }
}

