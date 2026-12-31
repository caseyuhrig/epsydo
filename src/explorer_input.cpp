#include "explorer_window.h"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

bool ExplorerWindow::handleSharedViewKey(const int key, const int action, const int mods) {
    const bool noMods = (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    const bool ctrlOnly = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;

    if (action == GLFW_PRESS) {
        if (ctrlOnly && key == GLFW_KEY_C) {
            if ((mods & GLFW_MOD_SHIFT) != 0) {
                enqueueCommand(WindowCommandKind::CopyPath);
            } else {
                enqueueCommand(WindowCommandKind::CopyImage);
            }
            return true;
        }
        if (key == GLFW_KEY_F2 && noMods) {
            enqueueCommand(WindowCommandKind::Rename);
            return true;
        }
        if (key == GLFW_KEY_T && noMods) {
            enqueueCommand(WindowCommandKind::ToggleThumbnailMode);
            return true;
        }
        if (key == GLFW_KEY_B && noMods) {
            enqueueCommand(WindowCommandKind::ToggleBlackBackground);
            return true;
        }
        if (key == GLFW_KEY_S && noMods) {
            enqueueCommand(WindowCommandKind::CycleSort);
            return true;
        }
        if (key == GLFW_KEY_SPACE && noMods) {
            enqueueCommand(WindowCommandKind::ToggleFavorite);
            return true;
        }
        if (key == GLFW_KEY_M && noMods) {
            enqueueCommand(WindowCommandKind::MoveFavorites);
            return true;
        }
        if (key == GLFW_KEY_I && noMods) {
            enqueueCommand(WindowCommandKind::ToggleInfo);
            return true;
        }
        if ((key == GLFW_KEY_D || key == GLFW_KEY_DELETE) && noMods) {
            enqueueCommand(WindowCommandKind::Delete);
            return true;
        }
        if (key == GLFW_KEY_TAB && noMods) {
            enqueueCommand(WindowCommandKind::ToggleHud);
            return true;
        }
        if (key == GLFW_KEY_P && noMods) {
            enqueueCommand(WindowCommandKind::ToggleSlideshow);
            return true;
        }
        if ((key == GLFW_KEY_BACKSPACE && noMods) ||
            (key == GLFW_KEY_UP && (mods & GLFW_MOD_ALT) != 0)) {
            enqueueCommand(WindowCommandKind::ParentFolder);
            return true;
        }
        if (key == GLFW_KEY_F11 ||
            ((key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) && (mods & GLFW_MOD_ALT))) {
            enqueueCommand(WindowCommandKind::ToggleFullscreen);
            return true;
        }
    }

    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if (noMods) {
            if (key == GLFW_KEY_RIGHT_BRACKET) {
                enqueueCommand(WindowCommand::withDelta(WindowCommandKind::StepFavorite, 1));
                return true;
            }
            if (key == GLFW_KEY_LEFT_BRACKET) {
                enqueueCommand(WindowCommand::withDelta(WindowCommandKind::StepFavorite, -1));
                return true;
            }
        }
    }
    return false;
}

void ExplorerWindow::enqueueCommand(WindowCommand cmd) {
    switch (cmd.kind) {
        case WindowCommandKind::ZoomImageAt:
            for (WindowCommand& existing : pendingCommands) {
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
            for (WindowCommand& existing : pendingCommands) {
                if (existing.kind == cmd.kind) {
                    existing.intArg += cmd.intArg;
                    return;
                }
            }
            break;
        case WindowCommandKind::ShowContextMenu:
        case WindowCommandKind::DropPath:
            for (WindowCommand& existing : pendingCommands) {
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
            for (const WindowCommand& existing : pendingCommands) {
                if (existing.kind == cmd.kind) {
                    return;
                }
            }
            break;
        default:
            break;
    }
    pendingCommands.push_back(std::move(cmd));
}

void ExplorerWindow::handleExplorerDropdownAction(const ExplorerMenuAction act) {
    closeDropdown();
    switch (act) {
        case ExplorerMenuAction::SortLastModified:
            applySortOrder(FolderSortOrder::LastModified);
            break;
        case ExplorerMenuAction::SortName:
            applySortOrder(FolderSortOrder::Name);
            break;
        case ExplorerMenuAction::SortAscending:
            applySortDirection(true);
            break;
        case ExplorerMenuAction::SortDescending:
            applySortDirection(false);
            break;
        case ExplorerMenuAction::ViewGridUniform:
            setThumbGalleryMode(false);
            break;
        case ExplorerMenuAction::ViewGalleryJustified:
            setThumbGalleryMode(true);
            break;
        case ExplorerMenuAction::SizeExtraLarge:
            setThumbCellSizePreset(320);
            break;
        case ExplorerMenuAction::SizeLarge:
            setThumbCellSizePreset(256);
            break;
        case ExplorerMenuAction::SizeMedium:
            setThumbCellSizePreset(216);
            break;
        case ExplorerMenuAction::SizeSmall:
            setThumbCellSizePreset(144);
            break;
        case ExplorerMenuAction::SizeCompact:
            setThumbCellSizePreset(112);
            break;
        case ExplorerMenuAction::ToggleFilenames:
            enqueueCommand(WindowCommandKind::ToggleCaptions);
            break;
        case ExplorerMenuAction::ToggleOnlineMediaArt:
            setOnlineMediaArt(!onlineMediaArt);
            break;
        case ExplorerMenuAction::ToggleMoviePosters:
            setUseMoviePosters(!useMoviePosters);
            break;
        case ExplorerMenuAction::ConfigureTmdbApiKey:
            promptTmdbApiKey();
            break;
        case ExplorerMenuAction::ToggleFavoritesOnly:
            enqueueCommand(WindowCommandKind::ToggleFavoritesFilter);
            break;
        case ExplorerMenuAction::ToggleMinimalMode:
            enqueueCommand(WindowCommandKind::ToggleExplorerChrome);
            break;
        case ExplorerMenuAction::FilterTypeAll:
            thumbFilterType = ExplorerFilterType::All;
            similarReviewActive = false;
            applyActiveFiltersAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterTypeImages:
            thumbFilterType = ExplorerFilterType::Images;
            similarReviewActive = false;
            applyActiveFiltersAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterTypeVideos:
            thumbFilterType = ExplorerFilterType::Videos;
            similarReviewActive = false;
            applyActiveFiltersAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterTypeAnimated:
            thumbFilterType = ExplorerFilterType::Animated;
            similarReviewActive = false;
            applyActiveFiltersAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterTypeFolders:
            thumbFilterType = ExplorerFilterType::Folders;
            similarReviewActive = false;
            applyActiveFiltersAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterOrientAny:
            thumbFilterOrient = ExplorerOrientationFilter::Any;
            similarReviewActive = false;
            applyActiveFiltersAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterOrientLandscape:
            thumbFilterOrient = ExplorerOrientationFilter::Landscape;
            similarReviewActive = false;
            ensureOrientationsCachedForFolder();
            applyActiveFiltersAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterOrientPortrait:
            thumbFilterOrient = ExplorerOrientationFilter::Portrait;
            similarReviewActive = false;
            ensureOrientationsCachedForFolder();
            applyActiveFiltersAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterOrientSquare:
            thumbFilterOrient = ExplorerOrientationFilter::Square;
            similarReviewActive = false;
            ensureOrientationsCachedForFolder();
            applyActiveFiltersAndRefresh(true);
            break;
        case ExplorerMenuAction::FilterClearAll:
            clearAllFilters(true);
            break;
        case ExplorerMenuAction::ToolFindSimilar:
            enqueueCommand(WindowCommandKind::FindSimilar);
            break;
        case ExplorerMenuAction::ToolExactDuplicates:
            enqueueCommand(WindowCommandKind::CheckDuplicates);
            break;
        case ExplorerMenuAction::ToolMoveFavorites:
            enqueueCommand(WindowCommandKind::MoveFavorites);
            break;
        default:
            break;
    }
}

void ExplorerWindow::handleExplorerAction(const ExplorerHitResult& hit, const bool middleClick) {
    switch (hit.action) {
        case ExplorerActionId::CaptionMinimize:
            windowHost.minimizeWindow();
            break;
        case ExplorerActionId::CaptionMaximize:
            toggleExplorerMaximize();
            break;
        case ExplorerActionId::CaptionClose:
            closeRequested = true;
            break;
        case ExplorerActionId::TabSelect:
            if (hit.index >= 0) {
                if (middleClick) closeExplorerTab(static_cast<size_t>(hit.index));
                else switchExplorerTab(static_cast<size_t>(hit.index));
            }
            break;
        case ExplorerActionId::TabClose:
            if (hit.index >= 0) closeExplorerTab(static_cast<size_t>(hit.index));
            break;
        case ExplorerActionId::TabNew:
            openNewExplorerTab(platform::userHomeDir());
            break;
        case ExplorerActionId::NavBack:
            navigateBackInTab();
            break;
        case ExplorerActionId::NavForward:
            navigateForwardInTab();
            break;
        case ExplorerActionId::NavUp:
            navigateToParentFolder();
            break;
        case ExplorerActionId::NavRefresh:
            enqueueCommand(WindowCommandKind::RefreshFolder);
            break;
        case ExplorerActionId::BreadcrumbClick:
            if (hit.index >= 0 && static_cast<size_t>(hit.index) < explorerState.breadcrumbs.size()) {
                const std::filesystem::path& target = explorerState.breadcrumbs[static_cast<size_t>(hit.index)].targetPath;
                if (middleClick) openNewExplorerTab(target);
                else navigateThumbnailDirectory(target, std::nullopt, true);
            }
            break;
        case ExplorerActionId::CmdNewFolder: {
            const std::filesystem::path dir = activeFolderPath();
            if (!dir.empty()) {
                if (const auto created = platform::createNewSubfolder(dir)) {
                    clearAllFilters(/*refresh=*/false);
                    if (folderIndex.directory().empty()) {
                        folderIndex.setDirectory(dir);
                    } else {
                        folderIndex.refresh(std::nullopt);
                    }
                    folderWatcher.clearPending();
                    syncThumbFilesFromFolderIndex(*created, 0);
                    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
                    thumbQueueDirty = true;
                    thumbGridDirty = true;
                    starDirty = true;
                    uiDirty = true;
                    needsRender = true;
                } else {
                    showToast("Create Folder Failed", "Could not create a new subfolder here.", ModalTone::Danger, 2800);
                }
            }
            break;
        }
        case ExplorerActionId::CmdRename:
            enqueueCommand(WindowCommandKind::Rename);
            break;
        case ExplorerActionId::CmdDelete:
            closeDropdown();
            enqueueCommand(WindowCommandKind::Delete);
            break;
        case ExplorerActionId::CmdSortMenu:
            setOpenDropdown(openDropdown == ExplorerDropdownKind::Sort
                    ? ExplorerDropdownKind::None : ExplorerDropdownKind::Sort);
            break;
        case ExplorerActionId::CmdViewMenu:
            setOpenDropdown(openDropdown == ExplorerDropdownKind::View
                    ? ExplorerDropdownKind::None : ExplorerDropdownKind::View);
            break;
        case ExplorerActionId::CmdFilterMenu:
            setOpenDropdown(openDropdown == ExplorerDropdownKind::Filter
                    ? ExplorerDropdownKind::None : ExplorerDropdownKind::Filter);
            break;
        case ExplorerActionId::CmdToolsMenu:
            setOpenDropdown(openDropdown == ExplorerDropdownKind::Tools
                    ? ExplorerDropdownKind::None : ExplorerDropdownKind::Tools);
            break;
        case ExplorerActionId::DropdownColorSwatch:
            if (hit.index >= 0 && hit.index <= 9) {
                const int nextCol = (hit.index == thumbFilterColor) ? 0 : hit.index;
                thumbFilterColor = nextCol;
                similarReviewActive = false;
                closeDropdown();
                if (thumbFilterColor != 0) {
                    ensureColorMasksCachedForFolder();
                }
                applyActiveFiltersAndRefresh(true);
            }
            break;
        case ExplorerActionId::DropdownItem:
            if (hit.index >= 0 && static_cast<size_t>(hit.index) < explorerRegions.dropdownItems.size()) {
                const auto& item = explorerRegions.dropdownItems[static_cast<size_t>(hit.index)];
                if (!item.isSeparator && item.enabled) {
                    handleExplorerDropdownAction(item.menuAction);
                }
            }
            break;
        case ExplorerActionId::DropdownDismiss:
            closeDropdown();
            break;
        case ExplorerActionId::DropdownBackdrop:
            break;
        case ExplorerActionId::CmdThumbSmaller:
            enqueueCommand(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, -24));
            break;
        case ExplorerActionId::CmdThumbLarger:
            enqueueCommand(WindowCommand::withDelta(WindowCommandKind::AdjustThumbSize, 24));
            break;
        case ExplorerActionId::CmdToggleChrome:
            enqueueCommand(WindowCommandKind::ToggleExplorerChrome);
            break;
        case ExplorerActionId::NavTreeToggleExpand:
        case ExplorerActionId::NavTreeActivate: {
            NavTreeItem* item = findNavTreeItem(navRoots, hit.nodeId);
            if (item == nullptr) break;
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
                        getOrLoadNavIconLayer(child.node);
                        item->children.push_back(std::move(child));
                    }
                    if (item->children.empty()) {
                        item->node.hasChildren = false;
                        navRowsCacheDirty = true;
                    }
                }
                if (!item->children.empty()) {
                    item->expanded = !item->expanded;
                    navRowsCacheDirty = true;
                } else if (item->node.isVirtualLink) {
                    platform::activateVirtualNavNode(item->node);
                }
                uiDirty = true;
                needsRender = true;
            } else if (!item->node.fsPath.empty()) {
                if (middleClick) openNewExplorerTab(item->node.fsPath);
                else navigateThumbnailDirectory(item->node.fsPath, std::nullopt, true);
            } else if (item->node.isVirtualLink) {
                platform::activateVirtualNavNode(item->node);
            }
            break;
        }
        default:
            break;
    }
}

void ExplorerWindow::handleDroppedPath(const std::filesystem::path& droppedPath) {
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
        openDirectoryInThumbnails(clean);
        return;
    }
    std::error_code sizeEc;
    if (std::filesystem::file_size(clean, sizeEc) == 0 && !sizeEc) {
        showUserMessage("Image file is empty: " + utf8FromPath(clean), true);
        return;
    }
    if (!loadImage(clean, !fullscreen, true)) {
        showUserMessage("Could not open image: " + utf8FromPath(clean), true);
    }
}

void ExplorerWindow::showContextMenu(const int screenX, const int screenY) {
    if (transferInProgress || modalActive || activeWindow() == nullptr) return;
    stopVideoPreview();
    closeDropdown();
    closeContextMenu();
    reloadFavoritesIfChanged();

    int clientX = 0;
    int clientY = 0;
    if (!windowHost.screenToClient(activeSlot, screenX, screenY, clientX, clientY)) {
        return;
    }

    ExplorerContextMenuRequest req;
    req.inImageView = !thumbnailMode;
    std::filesystem::path folderTarget;

    if (thumbnailMode) {
        const ExplorerHitResult uiHit = hitTestExplorerUi(
                explorerRegions, explorerState, static_cast<float>(clientX), static_cast<float>(clientY));
        if (uiHit.action == ExplorerActionId::NavTreeActivate ||
            uiHit.action == ExplorerActionId::NavTreeToggleExpand) {
            if (const NavTreeItem* navItem = findNavTreeItem(navRoots, uiHit.nodeId);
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
                   static_cast<size_t>(uiHit.index) < explorerState.breadcrumbs.size()) {
            const std::filesystem::path& crumbPath =
                    explorerState.breadcrumbs[static_cast<size_t>(uiHit.index)].targetPath;
            std::error_code dirEc;
            if (!crumbPath.empty() && std::filesystem::is_directory(crumbPath, dirEc) && !dirEc) {
                req.selectedPaths.push_back(crumbPath);
                req.singleIsFolder = true;
                req.fromNavOrBreadcrumb = true;
                folderTarget = crumbPath;
            }
        } else {
            const int hit = hitTestThumbnail(clientX, clientY);
            if (hit >= 0 && static_cast<size_t>(hit) < thumbFiles.size()) {
                const size_t hitIdx = static_cast<size_t>(hit);
                selectThumbnailIndex(hitIdx, false,
                        thumbSelection.contains(thumbFiles[hitIdx]) ? SelectMode::FocusOnly : SelectMode::Only);

                if (thumbSelection.size() > 1) {
                    req.selectedPaths.reserve(thumbSelection.size());
                    for (const std::filesystem::path& p : thumbFiles) {
                        if (thumbSelection.contains(p)) {
                            req.selectedPaths.push_back(p);
                        }
                    }
                } else {
                    req.selectedPaths.push_back(thumbFiles[hitIdx]);
                    if (isThumbDirectory(hitIdx)) {
                        req.singleIsFolder = true;
                        folderTarget = thumbFiles[hitIdx];
                    } else {
                        const platform::ShellShortcutInfo lnk = platform::resolveShellShortcut(thumbFiles[hitIdx]);
                        if (lnk.isShortcut && !lnk.hasArguments && lnk.targetExists && lnk.targetIsDirectory) {
                            req.singleIsFolder = true;
                            folderTarget = lnk.targetPath;
                        }
                    }
                }
            }
        }
    } else {
        const std::filesystem::path curTarget = activeContextPath();
        if (!curTarget.empty()) {
            req.selectedPaths.push_back(curTarget);
        }
    }

    const std::filesystem::path singleFile =
            (req.selectedPaths.size() == 1 && !req.singleIsFolder) ? req.selectedPaths[0] : std::filesystem::path{};

    req.infoOpen = windowHost.isMetadataWindowOpen();
    req.isFavorite = !singleFile.empty() && favorites.contains(singleFile);
    req.hasFolderFavorites = hasFavoritesInFolder();
    req.favoritesFilterActive = thumbFavoritesOnly;
    req.hasThumbItems = !showingEmptyMessage &&
            (folderIndex.imageCount() > 0 || !folderIndex.allDirectories().empty());
    req.hasFolderImages = !showingEmptyMessage && folderIndex.imageCount() > 0;
    req.canCheckDuplicates = !showingEmptyMessage && folderIndex.imageCount() >= 2;
    req.minimalMode = !explorerChromeVisible;
    req.showFilenames = thumbCaptionsVisible;
    req.galleryMode = thumbGalleryMode;
    req.onlineMediaArt = onlineMediaArt;
    req.useMoviePosters = useMoviePosters;
    req.hasParentFolder = hasParentFolder();
    req.blackBackgroundChecked = blackBackground;
    req.isZoomed = !thumbnailMode && !showingEmptyMessage && hasLoadedImage && std::abs(zoomLevel - 1.0) > 0.01;
    req.canTransform = !thumbnailMode && !showingEmptyMessage && hasLoadedImage;
    req.hudPinned = hudPinned;
    req.isAnimated = activeAnimation.has_value() && activeAnimation->isAnimated();
    req.animPaused = animPaused;
    req.slideshowActive = slideshowActive;
    req.slideshowIntervalMs = slideshowIntervalMs;
    req.slideshowShuffle = slideshowShuffle;
    req.activeSizeMode = (viewSizeMode == ViewSizeMode::Fullscreen)
            ? 1
            : (viewSizeMode == ViewSizeMode::Actual ? 2 : 0);
    req.activeSortMode = (folderIndex.sortOrder() == FolderSortOrder::LastModified) ? 0 : 1;
    req.sortAscending = folderIndex.sortAscending();

    UiMenuModel model = ExplorerContextMenu::build(req);
    if (model.items.empty()) return;

    contextMenuPaths = req.selectedPaths;
    contextMenuFolderTarget = folderTarget;
    contextMenuSingleIsFolder = req.singleIsFolder;
    contextMenuFromNavOrBreadcrumb = req.fromNavOrBreadcrumb;

    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    const float anchorX = static_cast<float>(clientX - uiOffX);
    const float anchorY = static_cast<float>(clientY - uiOffY);

    ensureUiResourcesInitialized();
    contextMenu.open(std::move(model), anchorX, anchorY);
    contextMenu.layout(uiW, uiH, currentDpiScale(), uiFontForWindow());
    resetCursorIdle(true);
    windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::executeContextMenuAction(const ExplorerContextAction act) {
    const std::vector<std::filesystem::path> targetPaths = contextMenuPaths;
    const std::filesystem::path folderTarget = contextMenuFolderTarget;
    const bool singleIsFolder = contextMenuSingleIsFolder;
    const bool fromNavOrBreadcrumb = contextMenuFromNavOrBreadcrumb;
    closeContextMenu();

    switch (act) {
        case ExplorerContextAction::Open:
            if (targetPaths.size() == 1) {
                if (singleIsFolder) {
                    const std::filesystem::path dest = !folderTarget.empty() ? folderTarget : targetPaths[0];
                    navigateThumbnailDirectory(dest, std::nullopt, true);
                } else if (thumbnailMode) {
                    exitThumbnailModeAndOpenSelected();
                }
            }
            break;
        case ExplorerContextAction::OpenInNewTab:
            if (!folderTarget.empty()) {
                openNewExplorerTab(folderTarget);
            }
            break;
        case ExplorerContextAction::OpenInNewWindow:
            if (!folderTarget.empty()) {
                openFolderInNewWindow(folderTarget);
            }
            break;
        case ExplorerContextAction::OpenInSystemExplorer:
            if (!targetPaths.empty()) {
                platform::revealInFileManager(targetPaths[0]);
            } else if (!activeFolderPath().empty()) {
                platform::revealInFileManager(activeFolderPath());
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
                if (platform::copyTextToClipboard(activeWindow(), joined)) {
                    const std::string title = targetPaths.size() == 1
                            ? (singleIsFolder ? "Copied Folder Name" : "Copied Filename")
                            : "Copied Filenames";
                    const std::string sub = targetPaths.size() == 1
                            ? joined
                            : (std::to_string(targetPaths.size()) + " names copied");
                    showToast(title, sub, ModalTone::Positive, 2000);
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
                if (platform::copyTextToClipboard(activeWindow(), joined)) {
                    const std::string title = (targetPaths.size() == 1) ? "Copied Path" : "Copied Paths";
                    std::string sub;
                    if (targetPaths.size() == 1) {
                        const std::filesystem::path full = resolveFullPath(targetPaths[0]);
                        sub = utf8FromPath(full.filename());
                        if (sub.empty()) sub = joined;
                    } else {
                        sub = std::to_string(targetPaths.size()) + " paths copied";
                    }
                    showToast(title, sub, ModalTone::Positive, 2000);
                }
            }
            break;
        case ExplorerContextAction::CopyImage:
            if (targetPaths.size() == 1 && !singleIsFolder &&
                FolderIndex::isSupportedImageExtension(targetPaths[0])) {
                if (copyImageToClipboard(activeWindow(), targetPaths[0])) {
                    showToast("Copied Image", utf8FromPath(targetPaths[0].filename()), ModalTone::Positive, 2000);
                } else {
                    showToast("Copy Failed", "Could not decode " + utf8FromPath(targetPaths[0].filename()),
                            ModalTone::Danger, 2800);
                }
            }
            break;
        case ExplorerContextAction::ImageInfo:
            toggleMetadataWindow();
            break;
        case ExplorerContextAction::Rename:
            if (!fromNavOrBreadcrumb) renameCurrentFile();
            break;
        case ExplorerContextAction::Delete:
            if (!fromNavOrBreadcrumb) deleteCurrentImage();
            break;
        case ExplorerContextAction::CheckDuplicates:
            checkForDuplicates();
            break;
        case ExplorerContextAction::ToggleFavorite:
            toggleFavorite();
            break;
        case ExplorerContextAction::PrevFavorite:
            navigateFavorite(-1);
            break;
        case ExplorerContextAction::NextFavorite:
            navigateFavorite(1);
            break;
        case ExplorerContextAction::FavoritesFilter:
            toggleFavoritesFilter();
            break;
        case ExplorerContextAction::MoveFavorites:
            moveFavorites();
            break;
        case ExplorerContextAction::Thumbnails:
            if (thumbnailMode) {
                exitThumbnailModeAndOpenSelected(true);
            } else {
                enterThumbnailMode();
            }
            break;
        case ExplorerContextAction::ToggleMinimalMode:
            toggleExplorerChrome();
            break;
        case ExplorerContextAction::ToggleFilenames:
            toggleThumbCaptions();
            break;
        case ExplorerContextAction::ToggleOnlineMediaArt:
            setOnlineMediaArt(!onlineMediaArt);
            break;
        case ExplorerContextAction::ToggleMoviePosters:
            setUseMoviePosters(!useMoviePosters);
            break;
        case ExplorerContextAction::ViewGridUniform:
            setThumbGalleryMode(false);
            break;
        case ExplorerContextAction::ViewGalleryJustified:
            setThumbGalleryMode(true);
            break;
        case ExplorerContextAction::ParentFolder:
            navigateToParentFolder();
            break;
        case ExplorerContextAction::NewFolder: {
            const std::filesystem::path dir = activeFolderPath();
            if (!dir.empty()) {
                if (const auto created = platform::createNewSubfolder(dir)) {
                    clearAllFilters(/*refresh=*/false);
                    if (folderIndex.directory().empty()) {
                        folderIndex.setDirectory(dir);
                    } else {
                        folderIndex.refresh(std::nullopt);
                    }
                    folderWatcher.clearPending();
                    syncThumbFilesFromFolderIndex(*created, 0);
                    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
                    thumbQueueDirty = true;
                    thumbGridDirty = true;
                    starDirty = true;
                    uiDirty = true;
                    needsRender = true;
                } else {
                    showToast("Create Folder Failed", "Could not create a new subfolder here.", ModalTone::Danger, 2800);
                }
            }
            break;
        }
        case ExplorerContextAction::RefreshFolder:
            refreshCurrentFolder();
            break;
        case ExplorerContextAction::SizeFit80:
            setViewSizeMode(ViewSizeMode::Fit80);
            break;
        case ExplorerContextAction::SizeFullscreen:
            setViewSizeMode(ViewSizeMode::Fullscreen);
            break;
        case ExplorerContextAction::SizeActual:
            setViewSizeMode(ViewSizeMode::Actual);
            break;
        case ExplorerContextAction::ResetZoom:
            resetZoom();
            break;
        case ExplorerContextAction::RotateCW:
            rotateImage(1);
            break;
        case ExplorerContextAction::RotateCCW:
            rotateImage(-1);
            break;
        case ExplorerContextAction::FlipHorizontal:
            flipImage(true);
            break;
        case ExplorerContextAction::FlipVertical:
            flipImage(false);
            break;
        case ExplorerContextAction::BlackBackground:
            toggleBlackBackground();
            break;
        case ExplorerContextAction::ToggleHud:
            toggleHudPinned();
            break;
        case ExplorerContextAction::AnimPlayPause:
            toggleAnimPause();
            break;
        case ExplorerContextAction::SlideshowToggle:
            toggleSlideshow();
            break;
        case ExplorerContextAction::SlideshowInterval2s:
            setSlideshowInterval(2000);
            break;
        case ExplorerContextAction::SlideshowInterval4s:
            setSlideshowInterval(4000);
            break;
        case ExplorerContextAction::SlideshowInterval6s:
            setSlideshowInterval(6000);
            break;
        case ExplorerContextAction::SlideshowInterval10s:
            setSlideshowInterval(10000);
            break;
        case ExplorerContextAction::SlideshowShuffle:
            toggleSlideshowShuffle();
            break;
        case ExplorerContextAction::SortLastModified:
            applySortOrder(FolderSortOrder::LastModified);
            break;
        case ExplorerContextAction::SortName:
            applySortOrder(FolderSortOrder::Name);
            break;
        case ExplorerContextAction::SortAscending:
            applySortDirection(true);
            break;
        case ExplorerContextAction::SortDescending:
            applySortDirection(false);
            break;
        case ExplorerContextAction::ExtractHere:
            extractArchives(targetPaths, 0);
            break;
        case ExplorerContextAction::ExtractToSubfolder:
            extractArchives(targetPaths, 1);
            break;
        case ExplorerContextAction::ExtractToPrompt:
            extractArchives(targetPaths, 2);
            break;
        case ExplorerContextAction::CompressToZip:
            compressPathsToZip(targetPaths);
            break;
        case ExplorerContextAction::Quit:
            closeRequested = true;
            break;
        case ExplorerContextAction::None:
            break;
    }
}

void ExplorerWindow::processPendingCommands() {
    if (pendingCommands.empty()) return;
    std::vector<WindowCommand> batch;
    batch.swap(pendingCommands);
    for (const WindowCommand& cmd : batch) {
        if (closeRequested) break;
        switch (cmd.kind) {
            case WindowCommandKind::ShowContextMenu:
                showContextMenu(cmd.intArg, cmd.intArg2);
                break;
            case WindowCommandKind::CopyImage: {
                const std::filesystem::path imgPath = activeContextFilePath();
                const std::filesystem::path itemPath = activeContextPath();
                if (!imgPath.empty() && FolderIndex::isSupportedImageExtension(imgPath)) {
                    if (copyImageToClipboard(activeWindow(), imgPath)) {
                        showToast("Copied Image", utf8FromPath(imgPath.filename()), ModalTone::Positive, 2000);
                    } else {
                        showToast("Copy Failed", "Could not decode " + utf8FromPath(imgPath.filename()), ModalTone::Danger, 2800);
                    }
                } else if (!itemPath.empty()) {
                    const std::string fname = utf8FromPath(resolveFullPath(itemPath).filename());
                    if (platform::copyTextToClipboard(activeWindow(), fname)) {
                        showToast("Copied Filename", fname, ModalTone::Positive, 2000);
                    }
                }
                break;
            }
            case WindowCommandKind::CopyPath: {
                const std::filesystem::path itemPath = activeContextPath();
                if (!itemPath.empty()) {
                    const std::string full = utf8FromPath(resolveFullPath(itemPath));
                    if (platform::copyTextToClipboard(activeWindow(), full)) {
                        showToast("Copied Path", utf8FromPath(resolveFullPath(itemPath).filename()), ModalTone::Positive, 2000);
                    }
                }
                break;
            }
            case WindowCommandKind::Rename:
                renameCurrentFile();
                break;
            case WindowCommandKind::ToggleThumbnailMode:
                if (thumbnailMode) {
                    exitThumbnailModeAndOpenSelected(true);
                } else {
                    enterThumbnailMode();
                }
                break;
            case WindowCommandKind::ParentFolder:
                navigateToParentFolder();
                break;
            case WindowCommandKind::CycleSort:
                cycleSortOrder();
                break;
            case WindowCommandKind::ToggleFavorite:
                toggleFavorite();
                break;
            case WindowCommandKind::ToggleFavoritesFilter:
                toggleFavoritesFilter();
                break;
            case WindowCommandKind::MoveFavorites:
                moveFavorites();
                break;
            case WindowCommandKind::CheckDuplicates:
                checkForDuplicates();
                break;
            case WindowCommandKind::FindSimilar:
                checkForSimilarImages();
                break;
            case WindowCommandKind::ToggleInfo:
                toggleMetadataWindow();
                break;
            case WindowCommandKind::Delete:
                deleteCurrentImage();
                break;
            case WindowCommandKind::ToggleHud:
                toggleHudPinned();
                break;
            case WindowCommandKind::ToggleSlideshow:
                toggleSlideshow();
                break;
            case WindowCommandKind::ToggleAnimPause:
                toggleAnimPause();
                break;
            case WindowCommandKind::StepAnimFrame:
                if (cmd.intArg != 0) stepAnimationFrame(cmd.intArg);
                break;
            case WindowCommandKind::ResetZoom:
                resetZoom();
                break;
            case WindowCommandKind::RotateImage:
                if (cmd.intArg != 0) rotateImage(cmd.intArg);
                break;
            case WindowCommandKind::FlipH:
                flipImage(true);
                break;
            case WindowCommandKind::FlipV:
                flipImage(false);
                break;
            case WindowCommandKind::ZoomImageAt:
                zoomImageAt(cmd.doubleArg, cmd.doubleArg2, cmd.doubleArg3);
                break;
            case WindowCommandKind::AdjustThumbSize:
                if (cmd.intArg != 0) adjustThumbCellSize(cmd.intArg);
                break;
            case WindowCommandKind::OpenSelectedThumb:
                exitThumbnailModeAndOpenSelected();
                break;
            case WindowCommandKind::ToggleFullscreen:
                cycleViewSizeMode();
                break;
            case WindowCommandKind::ToggleBlackBackground:
                toggleBlackBackground();
                break;
            case WindowCommandKind::DisplayChanged:
                handleDisplayChanged();
                break;
            case WindowCommandKind::ThemeChanged:
                refreshSystemTheme();
                break;
            case WindowCommandKind::ToggleMaximize:
                toggleExplorerMaximize();
                break;
            case WindowCommandKind::ToggleExplorerChrome:
                toggleExplorerChrome();
                break;
            case WindowCommandKind::ToggleCaptions:
                toggleThumbCaptions();
                break;
            case WindowCommandKind::ToggleGalleryMode:
                setThumbGalleryMode(!thumbGalleryMode);
                break;
            case WindowCommandKind::NewTab:
                openNewExplorerTab(platform::userHomeDir());
                break;
            case WindowCommandKind::CloseTab:
                closeExplorerTab(activeTabIndex);
                break;
            case WindowCommandKind::CycleTab:
                if (cmd.intArg != 0 && explorerTabs.size() > 1) {
                    const ptrdiff_t n = static_cast<ptrdiff_t>(explorerTabs.size());
                    ptrdiff_t next = (static_cast<ptrdiff_t>(activeTabIndex) + cmd.intArg) % n;
                    if (next < 0) next += n;
                    switchExplorerTab(static_cast<size_t>(next));
                }
                break;
            case WindowCommandKind::NavBack:
                navigateBackInTab();
                break;
            case WindowCommandKind::NavForward:
                navigateForwardInTab();
                break;
            case WindowCommandKind::RefreshFolder:
                refreshCurrentFolder();
                break;
            case WindowCommandKind::DropPath:
                if (!cmd.pathArg.empty()) handleDroppedPath(cmd.pathArg);
                break;
            case WindowCommandKind::StepFavorite:
                if (cmd.intArg != 0) navigateFavorite(cmd.intArg);
                break;
            case WindowCommandKind::StepImage:
                if (!thumbnailMode && cmd.intArg != 0) {
                    navigateFolder(cmd.intArg);
                    if (slideshowActive) {
                        nextSlideshowTime = std::chrono::steady_clock::now() +
                                std::chrono::milliseconds(slideshowIntervalMs);
                    }
                }
                break;
        }
    }
}

namespace {

size_t searchByteIndexForX(ExplorerWindow& app, const float clientX) {
    const float s = std::max(1.0f, app.explorerRegions.dpiScale);
    const UiRect& pill = app.explorerRegions.searchPill;
    if (!pill.valid()) return app.searchInput.text.size();
    const float textX = pill.x0 + dip(EXPLORER_SEARCH_PAD_LEFT_DIP, s);
    const float textRight = pill.x1 - dip(EXPLORER_SEARCH_PAD_RIGHT_DIP, s);
    const float availW = std::max(0.0f, textRight - textX);
    return app.searchInput.byteIndexForX(
            app.uiFontForWindow(), UiFontSize::Regular,
            textX, availW, dip(EXPLORER_SEARCH_CARET_MARGIN_DIP, s), clientX);
}

void onChar(GLFWwindow* window, const unsigned int codepoint) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;
    const bool modalInput = app->modalActive && app->modalState.config.hasInput;
    const bool searchInput = !app->modalActive && app->thumbnailMode && app->searchFocused;
    if (!modalInput && !searchInput) return;
    if (codepoint < 32u || codepoint == 127u) return;

    std::string utf8;
    if (codepoint < 0x80u) {
        utf8.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800u) {
        utf8.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint < 0x10000u) {
        utf8.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint <= 0x10FFFFu) {
        utf8.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
    if (!utf8.empty()) {
        if (modalInput) {
            app->modalState.insertUtf8(utf8);
            app->uiDirty = true;
            app->needsRender = true;
        } else if (searchInput) {
            if (codepoint == '/' && std::exchange(app->ignoreNextSearchSlash, false)) {
                return;
            }
            if (app->searchInput.insertUtf8(utf8)) {
                app->searchCaretEpoch = std::chrono::steady_clock::now();
                app->applyActiveFiltersAndRefresh(true);
            }
        }
    }
}

void onKey(GLFWwindow* window, const int key, const int scancode, const int action, const int mods) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;

    if (app->modalActive) {
        if (action != GLFW_PRESS && action != GLFW_REPEAT) return;
        const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
        const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
        if (action == GLFW_PRESS) {
            if (key == GLFW_KEY_ESCAPE) {
                if (app->modalState.config.isProgress) {
                    if (!app->modalState.progressCanceling) {
                        app->modalState.progressCanceling = true;
                        app->uiDirty = true;
                        app->needsRender = true;
                    }
                } else {
                    app->modalState.accepted = false;
                    app->modalState.finished = true;
                }
                return;
            }
            if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
                app->tryConfirmActiveModal();
                return;
            }
            if (key == GLFW_KEY_SPACE && app->modalState.hasCheckbox() && !app->modalState.config.hasInput) {
                app->modalState.toggleCheckbox();
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
        }
        if (app->modalState.config.hasInput) {
            if (ctrl && key == GLFW_KEY_A) {
                app->modalState.selectAll();
            } else if (ctrl && key == GLFW_KEY_C) {
                if (app->modalState.hasSelection()) {
                    platform::copyTextToClipboard(window, app->modalState.selectedText());
                }
            } else if (ctrl && key == GLFW_KEY_X) {
                if (app->modalState.hasSelection()) {
                    platform::copyTextToClipboard(window, app->modalState.selectedText());
                    app->modalState.deleteSelection();
                }
            } else if (ctrl && key == GLFW_KEY_V) {
                if (const char* clip = glfwGetClipboardString(window); clip != nullptr && *clip != '\0') {
                    std::string clean;
                    for (const char* p = clip; *p != '\0'; ++p) {
                        if (*p == '\r' || *p == '\n') break;
                        clean.push_back(*p);
                    }
                    app->modalState.insertUtf8(clean);
                }
            } else if (key == GLFW_KEY_BACKSPACE) {
                app->modalState.backspace();
            } else if (key == GLFW_KEY_DELETE) {
                app->modalState.deleteForward();
            } else if (key == GLFW_KEY_LEFT) {
                app->modalState.moveLeft(shift);
            } else if (key == GLFW_KEY_RIGHT) {
                app->modalState.moveRight(shift);
            } else if (key == GLFW_KEY_HOME) {
                app->modalState.moveHome(shift);
            } else if (key == GLFW_KEY_END) {
                app->modalState.moveEnd(shift);
            }
            app->uiDirty = true;
            app->needsRender = true;
        }
        return;
    }

    if (app->contextMenu.isOpen()) {
        if (action == GLFW_PRESS || action == GLFW_REPEAT) {
            UiMenuKey mk = UiMenuKey::None;
            switch (key) {
                case GLFW_KEY_UP: mk = UiMenuKey::Up; break;
                case GLFW_KEY_DOWN: mk = UiMenuKey::Down; break;
                case GLFW_KEY_LEFT: mk = UiMenuKey::Left; break;
                case GLFW_KEY_RIGHT: mk = UiMenuKey::Right; break;
                case GLFW_KEY_ENTER:
                case GLFW_KEY_KP_ENTER: mk = UiMenuKey::Enter; break;
                case GLFW_KEY_ESCAPE: mk = UiMenuKey::Escape; break;
                default: break;
            }
            if (mk != UiMenuKey::None) {
                int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
                app->contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
                const UiMenu::ClickResult res = app->contextMenu.onKey(
                        mk, uiW, uiH, app->currentDpiScale(), app->uiFontForWindow());
                if (res.invokedActionId != 0) {
                    app->executeContextMenuAction(static_cast<ExplorerContextAction>(res.invokedActionId));
                } else if (res.closed) {
                    app->closeContextMenu();
                } else if (res.consumed) {
                    app->uiDirty = true;
                    app->needsRender = true;
                }
            }
        }
        return;
    }

    if (app->transferInProgress) return;
    app->activeViewMode().onKey(*app, key, scancode, action, mods);
}

void onMouseButton(GLFWwindow* window, const int button, const int action, const int mods) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || window != app->activeWindow()) return;

    if (app->modalActive) {
        if (button != GLFW_MOUSE_BUTTON_LEFT) return;
        double cx = 0.0, cy = 0.0;
        glfwGetCursorPos(window, &cx, &cy);
        const ModalHitId hit = hitTestModalDialog(
                app->modalLayout, app->modalState, static_cast<float>(cx), static_cast<float>(cy));
        if (action == GLFW_PRESS) {
            if (hit == ModalHitId::InputBox && app->modalState.config.hasInput) {
                const size_t pos = app->modalState.byteIndexForInputX(
                        app->modalLayout, app->uiFontForWindow(), static_cast<float>(cx));
                app->modalState.clearSelectionTo(pos);
                app->modalState.draggingSelection = true;
            } else if (hit == ModalHitId::CancelButton || hit == ModalHitId::ConfirmButton || hit == ModalHitId::Checkbox) {
                app->modalState.pressed = hit;
            }
            app->uiDirty = true;
            app->needsRender = true;
        } else if (action == GLFW_RELEASE) {
            app->modalState.draggingSelection = false;
            const ModalHitId pressed = std::exchange(app->modalState.pressed, ModalHitId::None);
            app->uiDirty = true;
            app->needsRender = true;
            if (pressed == hit) {
                if (hit == ModalHitId::CancelButton) {
                    if (app->modalState.config.isProgress) {
                        app->modalState.progressCanceling = true;
                    } else {
                        app->modalState.accepted = false;
                        app->modalState.finished = true;
                    }
                } else if (hit == ModalHitId::ConfirmButton) {
                    app->tryConfirmActiveModal();
                } else if (hit == ModalHitId::Checkbox) {
                    app->modalState.toggleCheckbox();
                }
            }
        }
        return;
    }

    if (app->contextMenu.isOpen()) {
        if (button == GLFW_MOUSE_BUTTON_RIGHT) {
            // Let WM_CONTEXTMENU open a fresh menu at the new click location.
            return;
        }
        double cx = 0.0, cy = 0.0;
        glfwGetCursorPos(window, &cx, &cy);
        int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
        app->contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
        const UiMenu::ClickResult res = app->contextMenu.onMouseButton(
                static_cast<float>(cx - uiOffX),
                static_cast<float>(cy - uiOffY),
                button == GLFW_MOUSE_BUTTON_LEFT,
                action == GLFW_PRESS,
                uiW, uiH, app->currentDpiScale(), app->uiFontForWindow());
        if (res.invokedActionId != 0) {
            app->executeContextMenuAction(static_cast<ExplorerContextAction>(res.invokedActionId));
        } else if (res.closed) {
            app->closeContextMenu();
        } else if (res.consumed) {
            app->uiDirty = true;
            app->needsRender = true;
        }
        return;
    }

    if (app->transferInProgress) return;

    if (button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_PRESS &&
        app->hasActiveToast() && app->toastLayout.card.valid()) {
        double cx = 0.0, cy = 0.0;
        glfwGetCursorPos(window, &cx, &cy);
        if (app->toastLayout.card.contains(static_cast<float>(cx), static_cast<float>(cy))) {
            app->dismissToast();
            return;
        }
    }

    if (!app->thumbnailMode) {
        if (button == GLFW_MOUSE_BUTTON_MIDDLE && action == GLFW_PRESS) {
            app->enqueueCommand(WindowCommandKind::ResetZoom);
            return;
        }
        if (button == GLFW_MOUSE_BUTTON_LEFT) {
            if (action == GLFW_PRESS && app->isImageZoomed()) {
                glfwGetCursorPos(window, &app->panLastCursorX, &app->panLastCursorY);
                app->panningImage = true;
            } else if (action == GLFW_RELEASE) {
                app->panningImage = false;
            }
        }
        return;
    }

    double cx = 0.0;
    double cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    const bool middleClick = (button == GLFW_MOUSE_BUTTON_MIDDLE);

    if ((button == GLFW_MOUSE_BUTTON_LEFT || button == GLFW_MOUSE_BUTTON_MIDDLE) && action == GLFW_RELEASE) {
        if (button == GLFW_MOUSE_BUTTON_LEFT) {
            if (app->searchDragSelecting) {
                app->searchDragSelecting = false;
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
            if (app->tabDragging) {
                app->cancelTabDrag();
                return;
            }
            if (app->navSplitterDragging) {
                app->navSplitterDragging = false;
                const int savedNavW = app->navPaneWidthDip;
                app->updateFolderSettings([savedNavW](AppSettings& s) { s.navPaneWidthDip = savedNavW; });
            }
            if (app->navScrollbarDragging) {
                app->navScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
            }
            if (app->gridScrollbarDragging) {
                app->gridScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
            }
            if (std::exchange(app->pendingDoubleClickOpen, false)) {
                const int releaseHit = app->hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
                if (releaseHit >= 0 && static_cast<size_t>(releaseHit) == app->lastClickedThumb) {
                    app->enqueueCommand(WindowCommandKind::OpenSelectedThumb);
                }
                return;
            }
        }
        if (app->explorerPressedHit.action != ExplorerActionId::None &&
            middleClick == app->explorerPressedMiddle) {
            const ExplorerHitResult pressed = std::exchange(app->explorerPressedHit, {});
            app->explorerPressedMiddle = false;
            app->explorerState.pressed = {};
            app->uiDirty = true;
            app->needsRender = true;

            const ExplorerHitResult releaseHit = hitTestExplorerUi(
                    app->explorerRegions, app->explorerState, static_cast<float>(cx), static_cast<float>(cy));
            if (releaseHit.action == pressed.action &&
                releaseHit.index == pressed.index &&
                releaseHit.nodeId == pressed.nodeId) {
                app->handleExplorerAction(pressed, middleClick);
            }
        }
        return;
    }

    if ((button != GLFW_MOUSE_BUTTON_LEFT && button != GLFW_MOUSE_BUTTON_MIDDLE) || action != GLFW_PRESS) return;

    const ExplorerHitResult uiHit = hitTestExplorerUi(
            app->explorerRegions, app->explorerState, static_cast<float>(cx), static_cast<float>(cy));
    if (uiHit.action == ExplorerActionId::SearchClear && !middleClick) {
        app->searchInput.text.clear();
        app->searchInput.caretByte = 0;
        app->searchInput.selAnchorByte = 0;
        app->searchDragSelecting = false;
        app->searchCaretEpoch = std::chrono::steady_clock::now();
        app->applyActiveFiltersAndRefresh(true);
        return;
    }
    if (uiHit.action == ExplorerActionId::SearchBoxClick && !middleClick) {
        app->closeDropdown();
        const bool wasFocused = app->searchFocused;
        const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
        const size_t pos = searchByteIndexForX(*app, static_cast<float>(cx));
        app->searchFocused = true;
        if (wasFocused && shift) {
            app->searchInput.caretByte = pos;
        } else {
            app->searchInput.clearSelectionTo(pos);
        }
        app->searchDragSelecting = true;
        app->searchCaretEpoch = std::chrono::steady_clock::now();
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (app->searchFocused) {
        app->searchFocused = false;
        app->searchDragSelecting = false;
        app->uiDirty = true;
        app->needsRender = true;
    }
    if (uiHit.action == ExplorerActionId::DropdownDismiss) {
        app->closeDropdown();
        return;
    }
    if (uiHit.action == ExplorerActionId::DropdownBackdrop) {
        return;
    }
    if (!middleClick &&
        (uiHit.action == ExplorerActionId::CmdSortMenu ||
         uiHit.action == ExplorerActionId::CmdViewMenu ||
         uiHit.action == ExplorerActionId::CmdFilterMenu ||
         uiHit.action == ExplorerActionId::CmdToolsMenu)) {
        app->handleExplorerAction(uiHit, false);
        return;
    }
    if (uiHit.action == ExplorerActionId::NavSplitter && !middleClick) {
        app->navSplitterDragging = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::NavScrollbarUp && !middleClick) {
        const float step = std::max(28.0f, app->explorerRegions.navRowHeight * 3.0f);
        app->navScrollY = std::clamp(app->navScrollY - step, 0.0f, app->explorerRegions.navMaxScrollY);
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::NavScrollbarDown && !middleClick) {
        const float step = std::max(28.0f, app->explorerRegions.navRowHeight * 3.0f);
        app->navScrollY = std::clamp(app->navScrollY + step, 0.0f, app->explorerRegions.navMaxScrollY);
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::NavScrollbar && !middleClick) {
        const UiRect& th = app->explorerRegions.navScrollbarThumb;
        app->navScrollbarDragging = true;
        if (th.valid() && static_cast<float>(cy) >= th.y0 && static_cast<float>(cy) <= th.y1) {
            app->navScrollbarDragOffsetY = static_cast<float>(cy) - th.y0;
        } else {
            app->navScrollbarDragOffsetY = th.height() * 0.5f;
            app->scrollNavToThumbTop(static_cast<float>(cy) - app->navScrollbarDragOffsetY);
        }
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::GridScrollbarUp && !middleClick) {
        const double step = static_cast<double>(std::max(1, app->thumbLayout.cellSize + app->thumbLayout.thumbGap)) * 0.6;
        app->thumbScrollY = std::clamp(app->thumbScrollY - step, 0.0, app->explorerState.gridMaxScrollY);
        app->thumbQueueDirty = true;
        app->thumbGridDirty = true;
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::GridScrollbarDown && !middleClick) {
        const double step = static_cast<double>(std::max(1, app->thumbLayout.cellSize + app->thumbLayout.thumbGap)) * 0.6;
        app->thumbScrollY = std::clamp(app->thumbScrollY + step, 0.0, app->explorerState.gridMaxScrollY);
        app->thumbQueueDirty = true;
        app->thumbGridDirty = true;
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::GridScrollbar && !middleClick) {
        const UiRect& th = app->explorerRegions.gridScrollbarThumb;
        app->gridScrollbarDragging = true;
        if (th.valid() && static_cast<float>(cy) >= th.y0 && static_cast<float>(cy) <= th.y1) {
            app->gridScrollbarDragOffsetY = static_cast<float>(cy) - th.y0;
        } else {
            app->gridScrollbarDragOffsetY = th.height() * 0.5f;
            app->scrollGridToThumbTop(static_cast<float>(cy) - app->gridScrollbarDragOffsetY);
        }
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    // Switching tabs with left-click fires immediately on press and arms tab drag/tear-off;
    // all window/toolbar/nav buttons arm on press and execute on mouse-up.
    if (uiHit.action == ExplorerActionId::TabSelect && !middleClick) {
        app->handleExplorerAction(uiHit, false);
        if (uiHit.index >= 0 && static_cast<size_t>(uiHit.index) < app->explorerTabs.size()) {
            app->tabDragging = true;
            app->tabDragIndex = static_cast<size_t>(uiHit.index);
            app->tabDragStartX = static_cast<float>(cx);
            app->tabDragStartY = static_cast<float>(cy);
            app->tabDragOffsetX = 0.0f;
            app->tabDragDetachThresholdDip = 10.0f;
            if (app->tabDragIndex < app->explorerRegions.tabRects.size()) {
                app->tabDragGrabOffsetX = std::clamp(
                        static_cast<float>(cx) - app->explorerRegions.tabRects[app->tabDragIndex].x0,
                        16.0f, 180.0f);
            } else {
                app->tabDragGrabOffsetX = 60.0f;
            }
            app->windowHost.setMouseCapture(app->activeSlot, true);
        }
        return;
    }
    if (uiHit.action != ExplorerActionId::None &&
        uiHit.action != ExplorerActionId::GridArea &&
        uiHit.action != ExplorerActionId::CaptionDrag) {
        app->explorerPressedHit = uiHit;
        app->explorerPressedMiddle = middleClick;
        app->explorerState.pressed = uiHit;
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }

    const int hit = app->hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
    const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0;
    const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
    if (hit < 0) {
        // Clicking the empty space around the items deselects everything.
        if (!middleClick && !ctrl && !shift && uiHit.action == ExplorerActionId::GridArea) app->clearThumbSelection();
        return;
    }

    const size_t hitIdx = static_cast<size_t>(hit);
    if (middleClick) {
        if (hitIdx < app->thumbFiles.size()) {
            if (app->isThumbDirectory(hitIdx)) {
                app->openNewExplorerTab(app->thumbFiles[hitIdx]);
            } else {
                const platform::ShellShortcutInfo lnk = platform::resolveShellShortcut(app->thumbFiles[hitIdx]);
                if (lnk.isShortcut && !lnk.hasArguments && lnk.targetExists && lnk.targetIsDirectory) {
                    app->openNewExplorerTab(lnk.targetPath);
                }
            }
        }
        return;
    }

    if (ctrl || shift) {
        app->selectThumbnailIndex(hitIdx, false,
                !shift ? SelectMode::Toggle : (ctrl ? SelectMode::AddRange : SelectMode::Range));
        app->lastClickedThumb = static_cast<size_t>(-1);  // Never the first half of a double-click.
        app->pendingDoubleClickOpen = false;
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - app->lastClickTime).count();
    const bool isDoubleClick = (hitIdx == app->lastClickedThumb &&
            elapsedMs >= 0 && elapsedMs <= static_cast<long long>(app->windowHost.doubleClickTimeMs()));

    app->lastClickedThumb = hitIdx;
    app->lastClickTime = now;
    app->selectThumbnailIndex(hitIdx, false);
    app->uiDirty = true;
    app->pendingDoubleClickOpen = isDoubleClick;
}

void onCursorPos(GLFWwindow* window, const double xpos, const double ypos) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || window != app->activeWindow()) return;

    if (app->modalActive) {
        if (app->modalState.draggingSelection && app->modalState.config.hasInput) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->modalState.draggingSelection = false;
            } else {
                app->modalState.caretPos = app->modalState.byteIndexForInputX(
                        app->modalLayout, app->uiFontForWindow(), static_cast<float>(xpos));
                app->modalState.resetBlink();
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
        }
        const ModalHitId hit = hitTestModalDialog(
                app->modalLayout, app->modalState, static_cast<float>(xpos), static_cast<float>(ypos));
        if (hit != app->modalState.hovered) {
            app->modalState.hovered = hit;
            app->uiDirty = true;
            app->needsRender = true;
        }
        const platform::CursorShape shape =
                (hit == ModalHitId::CancelButton || hit == ModalHitId::ConfirmButton || hit == ModalHitId::Checkbox)
                        ? platform::CursorShape::Hand
                        : platform::CursorShape::Arrow;
        app->windowHost.setCursorShape(app->activeSlot, shape);
        return;
    }

    if (app->contextMenu.isOpen()) {
        int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
        app->contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
        if (app->contextMenu.onMouseMove(
                    static_cast<float>(xpos - uiOffX),
                    static_cast<float>(ypos - uiOffY),
                    uiW, uiH, app->currentDpiScale(), app->uiFontForWindow())) {
            app->uiDirty = true;
            app->needsRender = true;
        }
        app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Arrow);
        return;
    }

    if (app->hasActiveToast() && app->toastLayout.card.valid()) {
        const float mx = static_cast<float>(xpos);
        const float my = static_cast<float>(ypos);
        const bool overCard = app->toastLayout.card.contains(mx, my);
        const bool overClose = app->toastLayout.closeBtn.contains(mx, my);
        if (overCard != app->toastHovered || overClose != app->toastCloseHovered) {
            app->toastHovered = overCard;
            app->toastCloseHovered = overClose;
            app->uiDirty = true;
            app->needsRender = true;
        }
        if (overCard) {
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Hand);
            return;
        }
    } else if (app->toastHovered || app->toastCloseHovered) {
        app->toastHovered = false;
        app->toastCloseHovered = false;
    }

    if (app->thumbnailMode) {
        if (app->searchDragSelecting) {
            if (!app->searchFocused || glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->searchDragSelecting = false;
            } else {
                const size_t pos = searchByteIndexForX(*app, static_cast<float>(xpos));
                if (pos != app->searchInput.caretByte) {
                    app->searchInput.caretByte = pos;
                    app->searchCaretEpoch = std::chrono::steady_clock::now();
                    app->uiDirty = true;
                    app->needsRender = true;
                }
                app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Arrow);
                return;
            }
        }
        if (app->tabDragging) {
            if (!platform::isPrimaryMouseButtonDown()) {
                app->cancelTabDrag();
                return;
            }
            const float mx = static_cast<float>(xpos);
            const float my = static_cast<float>(ypos);

            // Dragging the only tab moves the whole window; when another Explorer window is open,
            // use our live drag loop so hovering over another window's tab bar snaps it right in!
            if (app->explorerTabs.size() <= 1) {
                if (std::hypot(mx - app->tabDragStartX, my - app->tabDragStartY) > 6.0f) {
                    const int grabX = std::clamp(static_cast<int>(std::lround(app->tabDragStartX)), 12,
                            std::max(12, app->active().viewportWidth - 12));
                    const int grabY = std::clamp(static_cast<int>(std::lround(app->tabDragStartY)), 8, 44);
                    app->cancelTabDrag();
                    if (app->shared != nullptr && app->shared->windows.size() > 1) {
                        app->tearOffDragActive = true;
                        app->tearOffDragGrabX = grabX;
                        app->tearOffDragGrabY = grabY;
                        app->tearOffSourceWindowId = INVALID_WINDOW_ID;
                        app->tearOffLeftSourceTabBar = true;
                        app->tearOffLastWinX = INT32_MIN;
                        app->tearOffLastWinY = INT32_MIN;
                    } else {
                        app->windowHost.beginWindowDrag(app->activeSlot);
                    }
                }
                return;
            }

            const float dpi = std::max(1.0f, app->explorerRegions.dpiScale);
            const UiRect& tb = app->explorerRegions.titleBar;
            // If this tab just snapped in from slightly below/above the tab bar and the cursor
            // moves into the tab bar interior, re-anchor tabDragStartY so entering from an edge
            // never immediately re-triggers tear-off.
            if ((app->tabDragStartY < tb.y0 || app->tabDragStartY > tb.y1) &&
                my >= tb.y0 && my <= tb.y1) {
                app->tabDragStartY = my;
            }
            const float detachPx = std::round(app->tabDragDetachThresholdDip * dpi);
            const float dy = my - app->tabDragStartY;
            const bool movingIntoBar =
                    (app->tabDragStartY > tb.y1 && dy < 0.0f) ||
                    (app->tabDragStartY < tb.y0 && dy > 0.0f);
            const bool pulledOffTabBar =
                    (!movingIntoBar && std::abs(dy) >= detachPx) ||
                    (mx < -detachPx) ||
                    (mx > static_cast<float>(app->active().viewportWidth) + detachPx);
            if (pulledOffTabBar) {
                // Immediately detach & spawn the new window right under the cursor (no preview box!).
                const size_t draggedIdx = app->tabDragIndex;
                app->cancelTabDrag();
                app->detachTabToNewWindow(draggedIdx, mx, my);
                return;
            }

            if (app->tabDragIndex < app->explorerRegions.tabRects.size()) {
                app->tabDragOffsetX = mx - app->tabDragStartX;
                const UiRect& curTabR = app->explorerRegions.tabRects[app->tabDragIndex];
                const float draggedCenter = (curTabR.x0 + curTabR.x1) * 0.5f + app->tabDragOffsetX;
                if (app->tabDragIndex > 0) {
                    const UiRect& leftR = app->explorerRegions.tabRects[app->tabDragIndex - 1];
                    if (draggedCenter < (leftR.x0 + leftR.x1) * 0.5f) {
                        const float pitch = curTabR.x0 - leftR.x0;
                        std::swap(app->explorerTabs[app->tabDragIndex], app->explorerTabs[app->tabDragIndex - 1]);
                        app->tabDragIndex--;
                        app->activeTabIndex = app->tabDragIndex;
                        app->tabDragStartX -= pitch;
                        app->tabDragOffsetX = mx - app->tabDragStartX;
                    }
                }
                if (app->tabDragIndex + 1 < app->explorerTabs.size() &&
                    app->tabDragIndex + 1 < app->explorerRegions.tabRects.size()) {
                    const UiRect& rightR = app->explorerRegions.tabRects[app->tabDragIndex + 1];
                    if (draggedCenter > (rightR.x0 + rightR.x1) * 0.5f) {
                        const float pitch = rightR.x0 - curTabR.x0;
                        std::swap(app->explorerTabs[app->tabDragIndex], app->explorerTabs[app->tabDragIndex + 1]);
                        app->tabDragIndex++;
                        app->activeTabIndex = app->tabDragIndex;
                        app->tabDragStartX += pitch;
                        app->tabDragOffsetX = mx - app->tabDragStartX;
                    }
                }
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Hand);
            app->uiDirty = true;
            app->needsRender = true;
            return;
        }
        if (app->navSplitterDragging) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->navSplitterDragging = false;
                const int savedNavW = app->navPaneWidthDip;
                app->updateFolderSettings([savedNavW](AppSettings& s) { s.navPaneWidthDip = savedNavW; });
                return;
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::ResizeEW);
            const float dpi = std::max(1.0f, app->explorerRegions.dpiScale);
            const int newDip = std::clamp(static_cast<int>(std::lround(xpos / dpi)), 140, 520);
            if (newDip != app->navPaneWidthDip) {
                app->navPaneWidthDip = newDip;
                app->prepareExplorerStateAndRegions(app->active().viewportWidth, app->active().viewportHeight);
                app->thumbQueueDirty = true;
                app->thumbGridDirty = true;
                app->uiDirty = true;
                app->needsRender = true;
            }
            return;
        }
        if (app->navScrollbarDragging) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->navScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Arrow);
            app->scrollNavToThumbTop(static_cast<float>(ypos) - app->navScrollbarDragOffsetY);
            return;
        }
        if (app->gridScrollbarDragging) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->gridScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Arrow);
            app->scrollGridToThumbTop(static_cast<float>(ypos) - app->gridScrollbarDragOffsetY);
            return;
        }

        const ExplorerHitResult hit = hitTestExplorerUi(
                app->explorerRegions, app->explorerState, static_cast<float>(xpos), static_cast<float>(ypos));
        // When a toolbar dropdown is open, hovering onto another dropdown trigger smoothly switches menus.
        if (app->openDropdown != ExplorerDropdownKind::None) {
            if (hit.action == ExplorerActionId::CmdSortMenu && app->openDropdown != ExplorerDropdownKind::Sort) {
                app->setOpenDropdown(ExplorerDropdownKind::Sort);
            } else if (hit.action == ExplorerActionId::CmdViewMenu && app->openDropdown != ExplorerDropdownKind::View) {
                app->setOpenDropdown(ExplorerDropdownKind::View);
            } else if (hit.action == ExplorerActionId::CmdFilterMenu && app->openDropdown != ExplorerDropdownKind::Filter) {
                app->setOpenDropdown(ExplorerDropdownKind::Filter);
            } else if (hit.action == ExplorerActionId::CmdToolsMenu && app->openDropdown != ExplorerDropdownKind::Tools) {
                app->setOpenDropdown(ExplorerDropdownKind::Tools);
            }
        }
        if (hit.action != app->explorerState.hovered.action ||
            hit.index != app->explorerState.hovered.index ||
            hit.nodeId != app->explorerState.hovered.nodeId) {
            app->explorerState.hovered = hit;
            app->uiDirty = true;
            app->needsRender = true;
        }

        // Update cursor shape: pointing finger on clickable sidebar items, buttons, tabs, breadcrumbs, dropdown items, arrows, and tiles!
        platform::CursorShape desiredCursor = platform::CursorShape::Arrow;
        int hoveredThumbIdx = -1;
        if (hit.action == ExplorerActionId::NavSplitter) {
            desiredCursor = platform::CursorShape::ResizeEW;
        } else if (hit.action == ExplorerActionId::NavScrollbar ||
                   hit.action == ExplorerActionId::GridScrollbar ||
                   hit.action == ExplorerActionId::DropdownBackdrop ||
                   hit.action == ExplorerActionId::DropdownDismiss) {
            desiredCursor = platform::CursorShape::Arrow;
        } else if (hit.action == ExplorerActionId::GridArea) {
            hoveredThumbIdx = app->hitTestThumbnail(static_cast<int>(xpos), static_cast<int>(ypos));
            if (hoveredThumbIdx >= 0) {
                desiredCursor = platform::CursorShape::Hand;
            }
        } else if (hit.action != ExplorerActionId::None &&
                   hit.action != ExplorerActionId::CaptionDrag) {
            desiredCursor = platform::CursorShape::Hand;
        }
        app->updateVideoHoverTarget(hoveredThumbIdx);
        app->windowHost.setCursorShape(app->activeSlot, desiredCursor);
        return;
    }

    if (!app->panningImage) return;
    if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS || !app->isImageZoomed()) {
        app->panningImage = false;
        return;
    }
    const double dx = xpos - app->panLastCursorX;
    const double dy = ypos - app->panLastCursorY;
    app->panLastCursorX = xpos;
    app->panLastCursorY = ypos;
    if (dx != 0.0 || dy != 0.0) {
        app->panPxX += dx;
        app->panPxY += dy;
        app->updateSlotLayout(app->active(), app->active().viewportWidth, app->active().viewportHeight);
        app->needsRender = true;
    }
}

void onScroll(GLFWwindow* window, const double xoffset, const double yoffset) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || app->modalActive || app->transferInProgress ||
        window != app->activeWindow() || yoffset == 0.0) {
        return;
    }
    if (app->contextMenu.isOpen()) {
        app->closeContextMenu();
        return;
    }
    app->activeViewMode().onScroll(*app, xoffset, yoffset);
}

void onFramebufferSize(GLFWwindow* window, const int width, const int height) {
    if (width <= 0 || height <= 0) return;
    if (auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window))) {
        if (app->suppressResizeRender || window != app->activeWindow()) return;
        app->resizePendingPresent = true;
        app->needsRender = true;
        if (!app->shown) return;
        // Render synchronously on WM_SIZE (Windows coalesces mouse moves during SC_SIZE)
        // so the newly-sized SwapChain is already presented before DWM composites the frame.
        app->renderSlot(app->active());
    }
}

void onWindowRefresh(GLFWwindow* window) {
    if (auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window))) {
        if (app->suppressResizeRender || window != app->activeWindow() || !app->shown) return;
        int curW = 0, curH = 0;
        app->windowHost.getClientSize(app->activeSlot, curW, curH);
        // Avoid submitting a duplicate frame immediately after WM_SIZE already presented this size.
        if (!app->needsRender &&
            curW == app->lastPresentedWidth &&
            curH == app->lastPresentedHeight) {
            return;
        }
        app->renderSlot(app->active());
    }
}

void onDrop(GLFWwindow* window, const int pathCount, const char** paths) {
    if (pathCount <= 0 || paths == nullptr || paths[0] == nullptr) return;
    if (auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window))) {
        if (app->transferInProgress) return;
        app->enqueueCommand(WindowCommand::dropPath(pathFromUtf8(paths[0])));
    }
}

}  // namespace

void attachViewerGlfwCallbacks(GLFWwindow* window) {
    glfwSetKeyCallback(window, [](GLFWwindow* w, int k, int s, int a, int m) {
        try { onKey(w, k, s, a, m); }
        catch (const std::exception& e) { logError(std::string("onKey exception: ") + e.what()); }
        catch (...) { logError("onKey unknown exception"); }
    });
    glfwSetCharCallback(window, [](GLFWwindow* w, unsigned int cp) {
        try { onChar(w, cp); }
        catch (const std::exception& e) { logError(std::string("onChar exception: ") + e.what()); }
        catch (...) { logError("onChar unknown exception"); }
    });
    glfwSetMouseButtonCallback(window, [](GLFWwindow* w, int b, int a, int m) {
        try { onMouseButton(w, b, a, m); }
        catch (const std::exception& e) { logError(std::string("onMouseButton exception: ") + e.what()); }
        catch (...) { logError("onMouseButton unknown exception"); }
    });
    glfwSetCursorPosCallback(window, [](GLFWwindow* w, double x, double y) {
        try { onCursorPos(w, x, y); }
        catch (const std::exception& e) { logError(std::string("onCursorPos exception: ") + e.what()); }
        catch (...) { logError("onCursorPos unknown exception"); }
    });
    glfwSetCursorEnterCallback(window, [](GLFWwindow* w, int entered) {
        try {
            if (entered == GLFW_FALSE) {
                if (auto* a = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(w)); a != nullptr) {
                    a->stopVideoPreview();
                }
            }
        } catch (...) {}
    });
    glfwSetScrollCallback(window, [](GLFWwindow* w, double x, double y) {
        try { onScroll(w, x, y); }
        catch (const std::exception& e) { logError(std::string("onScroll exception: ") + e.what()); }
        catch (...) { logError("onScroll unknown exception"); }
    });
    glfwSetFramebufferSizeCallback(window, [](GLFWwindow* w, int fw, int fh) {
        try { onFramebufferSize(w, fw, fh); }
        catch (const std::exception& e) { logError(std::string("onFramebufferSize exception: ") + e.what()); }
        catch (...) { logError("onFramebufferSize unknown exception"); }
    });
    glfwSetWindowRefreshCallback(window, [](GLFWwindow* w) {
        try { onWindowRefresh(w); }
        catch (const std::exception& e) { logError(std::string("onWindowRefresh exception: ") + e.what()); }
        catch (...) { logError("onWindowRefresh unknown exception"); }
    });
    glfwSetDropCallback(window, [](GLFWwindow* w, int count, const char** paths) {
        try { onDrop(w, count, paths); }
        catch (const std::exception& e) { logError(std::string("onDrop exception: ") + e.what()); }
        catch (...) { logError("onDrop unknown exception"); }
    });
}
