#include "explorer_window.hpp"
#include "view_mode/empty_folder_view_mode.hpp"
#include "view_mode/explorer_view_mode.hpp"
#include "view_mode/image_view_mode.hpp"

#include <filament/Engine.h>
#include <filament/Scene.h>
#include <utils/EntityManager.h>

#include <GLFW/glfw3.h>

#include <filesystem>
#include <optional>
#include <string>
#include <utility>

// =============================================================================
// ExplorerWindow core: view-mode dispatch, active path/title, theme & lifecycle
// =============================================================================

IViewMode& ExplorerWindow::activeViewMode() {
    static EmptyFolderViewMode sEmptyMode;
    static ExplorerViewMode sExplorerMode;
    static ImageViewMode sImageMode;
    if (showingEmptyMessage) return sEmptyMode;
    if (thumbnailMode) return sExplorerMode;
    return sImageMode;
}

const IViewMode& ExplorerWindow::activeViewMode() const {
    static const EmptyFolderViewMode sEmptyMode;
    static const ExplorerViewMode sExplorerMode;
    static const ImageViewMode sImageMode;
    if (showingEmptyMessage) return sEmptyMode;
    if (thumbnailMode) return sExplorerMode;
    return sImageMode;
}

std::filesystem::path ExplorerWindow::activeContextPath() const {
    return activeViewMode().activeContextPath(*this);
}

std::filesystem::path ExplorerWindow::activeContextFilePath() const {
    if (showingEmptyMessage) return {};
    if (thumbnailMode) {
        const std::optional<size_t> idx = activeThumbIndex();
        return (idx.has_value() && !isThumbDirectory(*idx)) ? thumbFiles[*idx] : std::filesystem::path{};
    }
    return currentFilePath;
}

std::filesystem::path ExplorerWindow::activeFolderPath() const {
    std::filesystem::path dir = folderIndex.directory();
    if (dir.empty()) {
        const std::filesystem::path target = activeContextFilePath();
        if (!target.empty()) {
            dir = resolveFullPathKeepLink(target).parent_path();
        }
    }
    if (!dir.empty()) {
        dir = stripTrailingSeparators(resolveFullPath(dir));
    }
    return dir;
}

std::string ExplorerWindow::buildPinnedHudText() {
    return activeViewMode().buildPinnedHudText(*this);
}

void ExplorerWindow::handleExternalFolderChange() {
    activeViewMode().onExternalFolderChange(*this);
}

void ExplorerWindow::handleDisplayChanged() {
    activeViewMode().onDisplayChanged(*this);
}

void ExplorerWindow::updateWindowTitle(const std::filesystem::path& filePath) {
    std::string title = "epsydo";
    if (thumbnailMode) {
        const std::filesystem::path folder = activeFolderPath();
        const std::filesystem::path& titleTarget = !folder.empty() ? folder : filePath;
        if (!titleTarget.empty()) {
            const std::string name = folderDisplayName(titleTarget);
            if (!name.empty()) title = name;
        }
    } else if (!filePath.empty()) {
        const std::string filename = utf8FromPath(resolveFullPathKeepLink(filePath).filename());
        if (!filename.empty()) title = filename;
    }
    currentTitle = std::move(title);
    windowHost.setTitle(currentTitle);
    if (thumbnailMode) {
        windowHost.setWindowIconForPath(activeFolderPath(), /*isDirectory=*/true);
    } else {
        windowHost.setWindowIconForPath(filePath, /*isDirectory=*/false);
    }
    if (windowHost.isMetadataWindowOpen()) {
        refreshMetadataWindow();
    }
}

void ExplorerWindow::refreshSystemTheme() {
    explorerTheme = ExplorerTheme::fromWindowsSystem();
    applyBackgroundClearColors();
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::destroy() {
    if (destroyed) return;
    destroyed = true;
    log("Shutdown started");
    stopVideoPreview();
    if (activeProgressTask) {
        activeProgressTask->requestCancel();
        activeProgressTask.reset();
    }
    transferInProgress = false;
    overlays.contextMenu.close();
    modalActive = false;
    modalValidator = nullptr;
    modalOnComplete = nullptr;
    cancelAsyncFilterJob();
    windowHost.closeMetadataWindow(-1);
    // Hide the viewer immediately so quitting feels instant and never triggers "Not Responding"
    // while background thumbnail/prefetch workers finish any in-flight decode.
    windowHost.hideAllSlots();
    // Signal all background workers to stop in parallel before joining any of them.
    folderWatcher.requestStop();
    folderIndex.requestStop();
    prefetcher.requestStop();
    thumbCache.requestStop();
    if (shared != nullptr) shared->mediaArt.cancelWindow(windowId);
    folderWatcher.stop();
    folderIndex.stop();
    prefetcher.stop();
    thumbCache.stop();
    if (engine != nullptr) {
        engine->flushAndWait();
        uiMesh.destroy(engine, scene);
        if (uiMaterialInstance != nullptr) {
            engine->destroy(uiMaterialInstance);
            uiMaterialInstance = nullptr;
        }
        boundUiFontDpiKey = 0;
        boundUiFontTexture = nullptr;
        boundUiFontGen = 0;
        hudOverlay.destroy(engine, scene);
        starMesh.destroy(engine, scene);
        if (starMaterialInstance != nullptr) {
            engine->destroy(starMaterialInstance);
            starMaterialInstance = nullptr;
        }
        thumbGridMesh.destroy(engine, scene);
        if (thumbArrayTexture != nullptr) {
            engine->destroy(thumbArrayTexture);
            thumbArrayTexture = nullptr;
        }
        if (thumbMaterialInstance != nullptr) {
            engine->destroy(thumbMaterialInstance);
            thumbMaterialInstance = nullptr;
        }
        if (quadInScene && scene != nullptr) {
            scene->remove(quadEntity);
            quadInScene = false;
        }
        if (quadEntity) {
            engine->destroy(quadEntity);
            utils::EntityManager::get().destroy(quadEntity);
            quadEntity = {};
        }
        if (imageTexture != nullptr) {
            engine->destroy(imageTexture);
            imageTexture = nullptr;
        }
        if (materialInstance != nullptr) {
            engine->destroy(materialInstance);
            materialInstance = nullptr;
        }
        if (vertexBuffer != nullptr) {
            engine->destroy(vertexBuffer);
            vertexBuffer = nullptr;
        }
        if (indexBuffer != nullptr) {
            engine->destroy(indexBuffer);
            indexBuffer = nullptr;
        }
        for (WindowSlot& slot : slots) {
            if (slot.view != nullptr) {
                engine->destroy(slot.view);
                slot.view = nullptr;
            }
            if (slot.renderer != nullptr) {
                engine->destroy(slot.renderer);
                slot.renderer = nullptr;
            }
            if (slot.swapChain != nullptr) {
                engine->destroy(slot.swapChain);
                slot.swapChain = nullptr;
            }
        }
        if (cameraEntity) {
            engine->destroyCameraComponent(cameraEntity);
            utils::EntityManager::get().destroy(cameraEntity);
            cameraEntity = {};
            camera = nullptr;
        }
        if (scene != nullptr) {
            engine->destroy(scene);
            scene = nullptr;
        }
        engine = nullptr;
    }
    for (WindowSlot& slot : slots) {
        if (slot.window != nullptr) {
            glfwDestroyWindow(slot.window);
            slot.window = nullptr;
        }
    }
    windowHost.detachAndDestroy();
    log("Window closed cleanly");
}
