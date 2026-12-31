#include "explorer_window.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// =============================================================================
// Context menu presentation (showContextMenu) & action execution
// =============================================================================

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
    req.hudPinned = hudOverlay.isPinned();
    req.isAnimated = animPlayer.isAnimated();
    req.animPaused = animPlayer.isPaused();
    req.slideshowActive = slideshow.isActive();
    req.slideshowIntervalMs = slideshow.intervalMs();
    req.slideshowShuffle = slideshow.isShuffled();
    req.activeSizeMode = (viewSizeMode == ViewSizeMode::Fullscreen)
            ? 1
            : (viewSizeMode == ViewSizeMode::Actual ? 2 : 0);
    req.activeSortMode = (folderIndex.sortOrder() == FolderSortOrder::LastModified) ? 0 : 1;
    req.sortAscending = folderIndex.sortAscending();

    UiMenuModel model = ExplorerContextMenu::build(req);
    if (model.items.empty()) return;

    int uiOffX = 0, uiOffY = 0, uiW = 1, uiH = 1;
    contextMenuUiBounds(uiOffX, uiOffY, uiW, uiH);
    const float anchorX = static_cast<float>(clientX - uiOffX);
    const float anchorY = static_cast<float>(clientY - uiOffY);

    ensureUiResourcesInitialized();
    overlays.contextMenu.open(
            std::move(model),
            anchorX,
            anchorY,
            std::move(req.selectedPaths),
            std::move(folderTarget),
            req.singleIsFolder,
            req.fromNavOrBreadcrumb);
    overlays.contextMenu.layout(uiW, uiH, currentDpiScale(), uiFontForWindow());
    resetCursorIdle(true);
    windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::executeContextMenuAction(const ExplorerContextAction act) {
    const std::vector<std::filesystem::path> targetPaths = overlays.contextMenu.targetPaths();
    const std::filesystem::path folderTarget = overlays.contextMenu.folderTarget();
    const bool singleIsFolder = overlays.contextMenu.singleIsFolder();
    const bool fromNavOrBreadcrumb = overlays.contextMenu.fromNavOrBreadcrumb();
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

