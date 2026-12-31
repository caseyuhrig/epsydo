#include "explorer_window.hpp"
#include "metadata.hpp"
#include "progress_task.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// =============================================================================
// Toasts, modal dialogs, async progress host, dropdown/menu state & metadata window
// =============================================================================

platform::ToastSoundKind ExplorerWindow::soundKindForTone(const ModalTone tone) {
    switch (tone) {
        case ModalTone::Positive: return platform::ToastSoundKind::Positive;
        case ModalTone::Warning: return platform::ToastSoundKind::Warning;
        case ModalTone::Danger: return platform::ToastSoundKind::Danger;
        case ModalTone::Custom: return platform::ToastSoundKind::Custom;
        case ModalTone::Info:
        default: return platform::ToastSoundKind::Info;
    }
}

void ExplorerWindow::showToast(
        const std::string& title,
        const std::string& message,
        const ModalTone tone,
        const int holdMs,
        const bool playChime) {
    if (title.empty() && message.empty()) return;
    overlays.toast.show(title, message, tone, holdMs, playChime);
    uiDirty = true;
    needsRender = true;
    if (playChime) {
        platform::playToastSound(soundKindForTone(tone));
    }
}

void ExplorerWindow::dismissToast() {
    if (!overlays.toast.isActive()) return;
    overlays.toast.dismiss();
    uiDirty = true;
    needsRender = true;
}

bool ExplorerWindow::isToastAnimating() const {
    return overlays.toast.isAnimating(modalActive);
}

void ExplorerWindow::tickToastTimer() {
    if (overlays.toast.tick(modalActive)) {
        uiDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::tryConfirmActiveModal() {
    if (!modalActive || modalState.config.isProgress) return;
    if (modalState.config.hasInput && modalValidator) {
        const std::string err = modalValidator(modalState.inputText);
        if (!err.empty()) {
            modalState.errorText = err;
            uiDirty = true;
            needsRender = true;
            return;
        }
    }
    modalState.accepted = true;
    modalState.finished = true;
}

void ExplorerWindow::openModalDialog(
        ModalDialogConfig cfg,
        std::function<std::string(const std::string&)> validator,
        ModalCompleteFn onComplete) {
    if (activeWindow() == nullptr || modalActive) {
        if (onComplete) onComplete(false, {}, false);
        return;
    }
    closeContextMenu();
    stopVideoPreview();
    ensureUiResourcesInitialized();

    modalState.init(std::move(cfg));
    modalValidator = std::move(validator);
    modalOnComplete = std::move(onComplete);
    modalCaretEpoch = std::chrono::steady_clock::now();
    lastModalCaretVisible = true;
    modalActive = true;
    resetCursorIdle(true);
    windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::openConfirmModal(
        const ModalTone tone,
        const std::string& title,
        const std::string& message,
        const std::string& confirmLabel,
        const std::string& cancelLabel,
        std::function<void(bool accepted)> onComplete,
        const ModalDefaultButton defaultButton,
        const ModalConfirmStyle confirmStyle) {
    ModalDialogConfig cfg;
    cfg.tone = tone;
    cfg.title = title;
    cfg.message = message;
    cfg.confirmLabel = confirmLabel;
    cfg.cancelLabel = cancelLabel;
    cfg.defaultButton = defaultButton;
    cfg.confirmStyle = confirmStyle;
    cfg.hasInput = false;
    openModalDialog(std::move(cfg), nullptr,
            [cb = std::move(onComplete)](const bool accepted, std::string, bool) {
                if (cb) cb(accepted);
            });
}

void ExplorerWindow::promptRemoveMissingPinnedNavLink(const platform::NavNode& node) {
    const std::string displayName = node.label.empty()
            ? utf8FromPath(node.fsPath.filename())
            : node.label;
    const std::string targetStr = utf8FromPath(node.fsPath);
    app_log::logWarn("Pinned nav link target does not exist: \"" + displayName + "\" -> \"" + targetStr + "\"");

    std::string message = "\"" + displayName + "\" points to a folder that no longer exists";
    if (!targetStr.empty()) {
        message += ":\n" + targetStr;
    } else {
        message += ".";
    }
    message += "\n\nDo you want to remove this pinned link?";

    openConfirmModal(
            ModalTone::Danger,
            "Remove Broken Link?",
            message,
            "Remove",
            "Cancel",
            [this, node, displayName](const bool accepted) {
                if (!accepted) return;
                std::string err;
                if (platform::unpinNavNode(node, err)) {
                    if (shared != nullptr) {
                        shared->removePinnedNavNode(node);
                    }
                    showToast("Link Removed",
                            "Removed \"" + displayName + "\" from Quick Access.",
                            ModalTone::Positive, 2400);
                } else {
                    const std::string detail = err.empty()
                            ? ("Could not remove \"" + displayName + "\" from Quick Access.")
                            : err;
                    openConfirmModal(
                            ModalTone::Danger,
                            "Could Not Remove Link",
                            detail,
                            "OK",
                            "");
                }
            },
            ModalDefaultButton::Cancel);
}

void ExplorerWindow::openInputModal(
        const ModalTone tone,
        const std::string& title,
        const std::string& message,
        const std::string& initialValue,
        const bool selectStemOnly,
        const std::string& confirmLabel,
        std::function<std::string(const std::string&)> validator,
        std::function<void(std::optional<std::string>)> onComplete) {
    ModalDialogConfig cfg;
    cfg.tone = tone;
    cfg.title = title;
    cfg.message = message;
    cfg.confirmLabel = confirmLabel;
    cfg.cancelLabel = "Cancel";
    cfg.hasInput = true;
    cfg.initialInput = initialValue;
    cfg.selectStemOnly = selectStemOnly;
    openModalDialog(std::move(cfg), std::move(validator),
            [cb = std::move(onComplete)](const bool accepted, std::string text, bool) {
                if (!cb) return;
                if (accepted) cb(std::move(text));
                else cb(std::nullopt);
            });
}

ProgressModalHost ExplorerWindow::makeProgressModalHost(
        const ModalTone tone,
        const std::string& title,
        const std::string& initialStatus) {
    ProgressModalHost host;
    host.open = [this, tone, title, initialStatus]() {
        if (activeWindow() == nullptr) return;
        stopVideoPreview();
        ensureUiResourcesInitialized();
        ModalDialogConfig cfg;
        cfg.tone = tone;
        cfg.title = title;
        cfg.message = initialStatus;
        cfg.cancelLabel = "Cancel";
        cfg.isProgress = true;
        modalState.init(std::move(cfg));
        modalValidator = nullptr;
        modalOnComplete = nullptr;
        modalActive = true;
        resetCursorIdle(true);
        windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
        uiDirty = true;
        needsRender = true;
    };
    host.update = [this](const std::string& statusText, const float fraction) {
        if (!modalActive || !modalState.config.isProgress) return;
        if (!statusText.empty() && !modalState.progressCanceling) {
            modalState.config.message = statusText;
        }
        modalState.progressFraction = std::clamp(fraction, 0.0f, 1.0f);
        uiDirty = true;
        needsRender = true;
    };
    host.checkCancel = [this]() -> bool {
        const bool closing = closeRequested ||
                (slots[0].window != nullptr && glfwWindowShouldClose(slots[0].window)) ||
                (slots[1].window != nullptr && glfwWindowShouldClose(slots[1].window));
        if (closing && modalActive && modalState.config.isProgress && !modalState.progressCanceling) {
            modalState.progressCanceling = true;
            uiDirty = true;
            needsRender = true;
        }
        return closing || (modalActive && modalState.config.isProgress && modalState.progressCanceling);
    };
    host.close = [this]() {
        if (!modalActive || !modalState.config.isProgress) return;
        modalActive = false;
        modalValidator = nullptr;
        modalOnComplete = nullptr;
        windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
        resetCursorIdle(true);
        if (!thumbnailMode) {
            uiMesh.hide(scene);
        }
        uiDirty = true;
        needsRender = true;
    };
    return host;
}

void ExplorerWindow::startProgressTask(
        const ModalTone tone,
        const std::string& title,
        const std::string& initialStatus,
        const size_t totalCount,
        ActiveProgressTask::WorkerFn workerFn,
        ActiveProgressTask::TickFn onTick,
        ActiveProgressTask::CompleteFn onComplete,
        const int showAfterMs) {
    if (activeProgressTask != nullptr) return;
    transferInProgress = true;
    resetCursorIdle(true);
    activeProgressTask = std::make_unique<ActiveProgressTask>(
            makeProgressModalHost(tone, title, initialStatus),
            title,
            initialStatus,
            totalCount,
            std::move(workerFn),
            std::move(onTick),
            std::move(onComplete),
            showAfterMs);
}

void ExplorerWindow::tickActiveModalAndTasks() {
    if (activeProgressTask != nullptr) {
        if (activeProgressTask->tick()) {
            const bool cancelled = activeProgressTask->wasCancelled();
            auto onComplete = activeProgressTask->takeOnComplete();
            activeProgressTask.reset();
            transferInProgress = false;
            resetCursorIdle(true);
            if (onComplete) {
                onComplete(cancelled);
            }
        }
    }

    if (modalActive && !modalState.config.isProgress) {
        const bool closing = closeRequested ||
                (slots[0].window != nullptr && glfwWindowShouldClose(slots[0].window)) ||
                (slots[1].window != nullptr && glfwWindowShouldClose(slots[1].window));
        if (modalState.finished || closing) {
            const bool accepted = modalState.accepted && !closing;
            std::string inputText = modalState.inputText;
            const bool checkboxChecked = modalState.config.checkboxChecked;
            ModalCompleteFn onComplete = std::move(modalOnComplete);
            modalActive = false;
            modalValidator = nullptr;
            modalOnComplete = nullptr;
            windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
            resetCursorIdle(true);
            if (!thumbnailMode) {
                uiMesh.hide(scene);
            }
            uiDirty = true;
            needsRender = true;
            if (onComplete) {
                onComplete(accepted, std::move(inputText), checkboxChecked);
            }
        } else if (modalState.config.hasInput) {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - modalCaretEpoch).count();
            const bool vis = ((ms / 530) % 2) == 0;
            if (vis != lastModalCaretVisible) {
                lastModalCaretVisible = vis;
                uiDirty = true;
                needsRender = true;
            }
        }
    }

    pollAsyncFilterJob();
}

void ExplorerWindow::closeDropdown() {
    if (openDropdown == ExplorerDropdownKind::None) return;
    openDropdown = ExplorerDropdownKind::None;
    explorerState.openDropdown = ExplorerDropdownKind::None;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::setOpenDropdown(const ExplorerDropdownKind kind) {
    if (openDropdown == kind) return;
    if (kind != ExplorerDropdownKind::None) {
        closeContextMenu();
        stopVideoPreview();
    }
    openDropdown = kind;
    explorerState.openDropdown = kind;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::closeContextMenu() {
    if (!overlays.contextMenu.close()) return;
    windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
    if (!thumbnailMode && !overlays.anyVisible(*this) && scene != nullptr) {
        uiMesh.hide(scene);
    }
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const {
    int fbW = active().viewportWidth;
    int fbH = active().viewportHeight;
    if (fbW <= 0 || fbH <= 0) {
        windowHost.getClientSize(activeSlot, fbW, fbH);
    }
    outOffX = 0;
    outOffY = 0;
    outW = std::max(1, fbW);
    outH = std::max(1, fbH);
    if (!thumbnailMode && useMonitorBackdropWindow()) {
        activeImageViewportSize(fbW, fbH, outOffX, outOffY, outW, outH);
        outW = std::max(1, outW);
        outH = std::max(1, outH);
    }
}

void ExplorerWindow::buildMetadataTitleAndText(std::string& outTitle, std::string& outText) const {
    const std::filesystem::path targetPath = activeContextFilePath();
    const int knownW = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageWidth : 0;
    const int knownH = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageHeight : 0;
    outText = formatImageMetadataReport(targetPath, knownW, knownH);
    outTitle = "Image Info";
    if (!targetPath.empty()) {
        const std::string fname = utf8FromPath(resolveFullPath(targetPath).filename());
        if (!fname.empty()) outTitle = fname + " - Metadata";
    }
}

void ExplorerWindow::refreshMetadataWindow() {
    if (!windowHost.isMetadataWindowOpen()) return;
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    windowHost.updateMetadataWindow(title, text);
}

void ExplorerWindow::openMetadataWindow() {
    std::string title, text;
    buildMetadataTitleAndText(title, text);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    windowHost.openMetadataWindow(toPlatformRect(mon), title, text);
}

void ExplorerWindow::closeMetadataWindow() {
    windowHost.closeMetadataWindow(activeSlot);
}

void ExplorerWindow::toggleMetadataWindow() {
    if (windowHost.isMetadataWindowOpen()) {
        closeMetadataWindow();
        log("Metadata window: closed");
    } else {
        openMetadataWindow();
        log("Metadata window: opened");
    }
}

