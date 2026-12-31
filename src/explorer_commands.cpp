#include "explorer_window.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// =============================================================================
// Explorer toolbar/UI actions, dropdown actions & deferred WindowCommand queue
// =============================================================================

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
            if (item->node.isPinned && !item->node.fsPath.empty()) {
                const std::filesystem::path cleanDir = resolveFullPath(stripTrailingSeparators(item->node.fsPath));
                std::error_code statusEc;
                const std::filesystem::file_status st = std::filesystem::status(cleanDir, statusEc);
                if (statusEc == std::errc::permission_denied) {
                    app_log::logWarn("Cannot access pinned folder \"" + item->node.label + "\": " +
                            utf8FromPath(cleanDir) + " (" + statusEc.message() + ")");
                    showToast("Folder Unavailable",
                            "Access denied for \"" + item->node.label + "\".",
                            ModalTone::Danger, 3000);
                    break;
                }
                const bool targetExists = !statusEc && std::filesystem::exists(st);
                if (!targetExists) {
                    promptRemoveMissingPinnedNavLink(item->node);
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
                    if (slideshow.isActive()) {
                        slideshow.resetTimer();
                    }
                }
                break;
        }
    }
}

