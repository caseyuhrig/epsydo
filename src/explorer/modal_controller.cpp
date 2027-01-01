#include "explorer/modal_controller.hpp"
#include "explorer/explorer_window.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <utility>

platform::ToastSoundKind ModalController::soundKindForTone(const ModalTone tone) {
    switch (tone) {
        case ModalTone::Positive: return platform::ToastSoundKind::Positive;
        case ModalTone::Warning: return platform::ToastSoundKind::Warning;
        case ModalTone::Danger: return platform::ToastSoundKind::Danger;
        case ModalTone::Custom: return platform::ToastSoundKind::Custom;
        case ModalTone::Info:
        default: return platform::ToastSoundKind::Info;
    }
}

void ModalController::showToast(
        const std::string& title,
        const std::string& message,
        const ModalTone tone,
        const int holdMs,
        const bool playChime) {
    if (title.empty() && message.empty()) return;
    win_.overlays.toast.show(title, message, tone, holdMs, playChime);
    win_.uiDirty = true;
    win_.needsRender = true;
    if (playChime) {
        platform::playToastSound(soundKindForTone(tone));
    }
}

void ModalController::dismissToast() {
    if (!win_.overlays.toast.isActive()) return;
    win_.overlays.toast.dismiss();
    win_.uiDirty = true;
    win_.needsRender = true;
}

bool ModalController::isToastAnimating() const {
    return win_.overlays.toast.isAnimating(active_);
}

void ModalController::tickToastTimer() {
    if (win_.overlays.toast.tick(active_)) {
        win_.uiDirty = true;
        win_.needsRender = true;
    }
}

void ModalController::tryConfirmActiveModal() {
    if (!active_ || state_.config.isProgress) return;
    if (state_.config.hasInput && validator_) {
        const std::string err = validator_(state_.inputText);
        if (!err.empty()) {
            state_.errorText = err;
            win_.uiDirty = true;
            win_.needsRender = true;
            return;
        }
    }
    state_.accepted = true;
    state_.finished = true;
}

void ModalController::openModalDialog(
        ModalDialogConfig cfg,
        std::function<std::string(const std::string&)> validator,
        CompleteFn onComplete) {
    if (win_.activeWindow() == nullptr || active_) {
        if (onComplete) onComplete(false, {}, false);
        return;
    }
    closeContextMenu();
    win_.thumbGrid.stopVideoPreview();
    win_.renderer.ensureUiResourcesInitialized();

    state_.init(std::move(cfg));
    validator_ = std::move(validator);
    onComplete_ = std::move(onComplete);
    caretEpoch_ = std::chrono::steady_clock::now();
    lastCaretVisible_ = true;
    active_ = true;
    win_.resetCursorIdle(true);
    win_.windowHost.setCursorShape(win_.surface.activeSlot, platform::CursorShape::Arrow);
    win_.uiDirty = true;
    win_.needsRender = true;
}

void ModalController::openConfirmModal(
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

void ModalController::promptRemoveMissingPinnedNavLink(const platform::NavNode& node) {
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
                    if (win_.runtime != nullptr) {
                        win_.runtime->removePinnedNavNode(node);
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

void ModalController::openInputModal(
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

ProgressModalHost ModalController::makeProgressModalHost(
        const ModalTone tone,
        const std::string& title,
        const std::string& initialStatus) {
    ProgressModalHost host;
    host.open = [this, tone, title, initialStatus]() {
        if (win_.activeWindow() == nullptr) return;
        win_.thumbGrid.stopVideoPreview();
        win_.renderer.ensureUiResourcesInitialized();
        ModalDialogConfig cfg;
        cfg.tone = tone;
        cfg.title = title;
        cfg.message = initialStatus;
        cfg.cancelLabel = "Cancel";
        cfg.isProgress = true;
        state_.init(std::move(cfg));
        validator_ = nullptr;
        onComplete_ = nullptr;
        active_ = true;
        win_.resetCursorIdle(true);
        win_.windowHost.setCursorShape(win_.surface.activeSlot, platform::CursorShape::Arrow);
        win_.uiDirty = true;
        win_.needsRender = true;
    };
    host.update = [this](const std::string& statusText, const float fraction) {
        if (!active_ || !state_.config.isProgress) return;
        if (!statusText.empty() && !state_.progressCanceling) {
            state_.config.message = statusText;
        }
        state_.progressFraction = std::clamp(fraction, 0.0f, 1.0f);
        win_.uiDirty = true;
        win_.needsRender = true;
    };
    host.checkCancel = [this]() -> bool {
        const bool closing = win_.closeRequested ||
                (win_.surface.slots[0].window != nullptr && glfwWindowShouldClose(win_.surface.slots[0].window)) ||
                (win_.surface.slots[1].window != nullptr && glfwWindowShouldClose(win_.surface.slots[1].window));
        if (closing && active_ && state_.config.isProgress && !state_.progressCanceling) {
            state_.progressCanceling = true;
            win_.uiDirty = true;
            win_.needsRender = true;
        }
        return closing || (active_ && state_.config.isProgress && state_.progressCanceling);
    };
    host.close = [this]() {
        if (!active_ || !state_.config.isProgress) return;
        active_ = false;
        validator_ = nullptr;
        onComplete_ = nullptr;
        win_.windowHost.setCursorShape(win_.surface.activeSlot, platform::CursorShape::Arrow);
        win_.resetCursorIdle(true);
        if (!win_.thumbnailMode) {
            win_.surface.hideUiMesh();
        }
        win_.uiDirty = true;
        win_.needsRender = true;
    };
    return host;
}

void ModalController::startProgressTask(
        const ModalTone tone,
        const std::string& title,
        const std::string& initialStatus,
        const size_t totalCount,
        ActiveProgressTask::WorkerFn workerFn,
        ActiveProgressTask::TickFn onTick,
        ActiveProgressTask::CompleteFn onComplete,
        const int showAfterMs) {
    if (activeProgressTask_ != nullptr) return;
    transferInProgress_ = true;
    win_.resetCursorIdle(true);
    activeProgressTask_ = std::make_unique<ActiveProgressTask>(
            makeProgressModalHost(tone, title, initialStatus),
            title,
            initialStatus,
            totalCount,
            std::move(workerFn),
            std::move(onTick),
            std::move(onComplete),
            showAfterMs);
}

void ModalController::tick() {
    if (activeProgressTask_ != nullptr) {
        if (activeProgressTask_->tick()) {
            const bool cancelled = activeProgressTask_->wasCancelled();
            auto onComplete = activeProgressTask_->takeOnComplete();
            activeProgressTask_.reset();
            transferInProgress_ = false;
            win_.resetCursorIdle(true);
            if (onComplete) {
                onComplete(cancelled);
            }
        }
    }

    if (active_ && !state_.config.isProgress) {
        const bool closing = win_.closeRequested ||
                (win_.surface.slots[0].window != nullptr && glfwWindowShouldClose(win_.surface.slots[0].window)) ||
                (win_.surface.slots[1].window != nullptr && glfwWindowShouldClose(win_.surface.slots[1].window));
        if (state_.finished || closing) {
            const bool accepted = state_.accepted && !closing;
            std::string inputText = state_.inputText;
            const bool checkboxChecked = state_.config.checkboxChecked;
            CompleteFn onComplete = std::move(onComplete_);
            active_ = false;
            validator_ = nullptr;
            onComplete_ = nullptr;
            win_.windowHost.setCursorShape(win_.surface.activeSlot, platform::CursorShape::Arrow);
            win_.resetCursorIdle(true);
            if (!win_.thumbnailMode) {
                win_.surface.hideUiMesh();
            }
            win_.uiDirty = true;
            win_.needsRender = true;
            if (onComplete) {
                onComplete(accepted, std::move(inputText), checkboxChecked);
            }
        } else if (state_.config.hasInput) {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - caretEpoch_).count();
            const bool vis = ((ms / 530) % 2) == 0;
            if (vis != lastCaretVisible_) {
                lastCaretVisible_ = vis;
                win_.uiDirty = true;
                win_.needsRender = true;
            }
        }
    }

    win_.filters.pollAsyncJob();
}

void ModalController::closeDropdown() {
    const bool closedOverlay = win_.overlays.dropdown.close();
    if (openDropdown_ == ExplorerDropdownKind::None && !closedOverlay) return;
    openDropdown_ = ExplorerDropdownKind::None;
    win_.windowHost.setCursorShape(win_.surface.activeSlot, platform::CursorShape::Arrow);
    win_.uiDirty = true;
    win_.needsRender = true;
}

void ModalController::setOpenDropdown(const ExplorerDropdownKind kind) {
    if (kind == ExplorerDropdownKind::None) {
        closeDropdown();
        return;
    }
    if (openDropdown_ == kind && win_.overlays.dropdown.isOpen()) return;
    closeContextMenu();
    win_.thumbGrid.stopVideoPreview();
    openDropdown_ = kind;

    auto dropdownKindForToolbarPos = [this](const float px, const float py) -> ExplorerDropdownKind {
        const int btnIdx = win_.controls.commandToolbar->hitTestButton(px, py);
        if (btnIdx < 0 || static_cast<size_t>(btnIdx) >= win_.controls.commandToolbar->buttons.size()) {
            return ExplorerDropdownKind::None;
        }
        switch (static_cast<ExplorerToolbarAction>(win_.controls.commandToolbar->buttons[static_cast<size_t>(btnIdx)].actionId)) {
            case ExplorerToolbarAction::SortMenu: return ExplorerDropdownKind::Sort;
            case ExplorerToolbarAction::ViewMenu: return ExplorerDropdownKind::View;
            case ExplorerToolbarAction::FilterMenu: return ExplorerDropdownKind::Filter;
            case ExplorerToolbarAction::ToolsMenu: return ExplorerDropdownKind::Tools;
            default: return ExplorerDropdownKind::None;
        }
    };

    DropdownOverlay::Callbacks cb;
    cb.buildLayout = [this](const int uiW, const int uiH, const float dpi, UiFontAtlas& font) -> UiDropdownLayout {
        if (!win_.explorerChromeVisible || openDropdown_ == ExplorerDropdownKind::None) return {};
        ExplorerToolbarAction anchorAct = ExplorerToolbarAction::None;
        if (openDropdown_ == ExplorerDropdownKind::Sort) anchorAct = ExplorerToolbarAction::SortMenu;
        else if (openDropdown_ == ExplorerDropdownKind::View) anchorAct = ExplorerToolbarAction::ViewMenu;
        else if (openDropdown_ == ExplorerDropdownKind::Filter) anchorAct = ExplorerToolbarAction::FilterMenu;
        else if (openDropdown_ == ExplorerDropdownKind::Tools) anchorAct = ExplorerToolbarAction::ToolsMenu;
        const UiRect anchorRect = win_.controls.commandToolbar->buttonRectForAction(static_cast<int>(anchorAct));
        if (!anchorRect.valid()) return {};
        const float minW = (openDropdown_ == ExplorerDropdownKind::Filter) ? 256.0f : 196.0f;
        return computeUiDropdownLayout(
                anchorRect, uiW, uiH, dpi, font, win_.commands.buildDropdownItems(), minW, 10);
    };
    cb.selectedColorIndex = [this]() { return win_.filters.filterColor; };
    cb.onInvokeItem = [this](const int actionId) {
        win_.commands.handleExplorerDropdownAction(static_cast<ExplorerMenuAction>(actionId));
    };
    cb.onSelectColor = [this](const int colorIdx) {
        if (colorIdx >= 0 && colorIdx <= 9) {
            const int nextCol = (colorIdx == win_.filters.filterColor) ? 0 : colorIdx;
            win_.filters.filterColor = nextCol;
            win_.filters.similarReviewActive = false;
            closeDropdown();
            if (win_.filters.filterColor != 0) {
                win_.filters.ensureColorMasksCachedForFolder();
            }
            win_.filters.applyAndRefresh(true);
        }
    };
    cb.onDismiss = [this]() { closeDropdown(); };
    cb.onHoverOutside = [this, dropdownKindForToolbarPos](const float px, const float py) {
        const ExplorerDropdownKind trig = dropdownKindForToolbarPos(px, py);
        if (trig == ExplorerDropdownKind::None) return false;
        if (trig != openDropdown_) {
            setOpenDropdown(trig);
        }
        return true;
    };
    cb.onPressOutside = [this, dropdownKindForToolbarPos](const float px, const float py) {
        const ExplorerDropdownKind trig = dropdownKindForToolbarPos(px, py);
        if (trig == ExplorerDropdownKind::None) return false;
        if (trig == openDropdown_) {
            closeDropdown();
        } else {
            setOpenDropdown(trig);
        }
        return true;
    };

    win_.overlays.dropdown.open(std::move(cb));
    win_.uiDirty = true;
    win_.needsRender = true;
}

void ModalController::closeContextMenu() {
    if (!win_.overlays.contextMenu.close()) return;
    win_.windowHost.setCursorShape(win_.surface.activeSlot, platform::CursorShape::Arrow);
    if (!win_.thumbnailMode && !win_.overlays.anyVisible(win_)) {
        win_.surface.hideUiMesh();
    }
    win_.uiDirty = true;
    win_.needsRender = true;
}

void ModalController::contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const {
    int fbW = win_.active().viewportWidth;
    int fbH = win_.active().viewportHeight;
    if (fbW <= 0 || fbH <= 0) {
        win_.windowHost.getClientSize(win_.surface.activeSlot, fbW, fbH);
    }
    outOffX = 0;
    outOffY = 0;
    outW = std::max(1, fbW);
    outH = std::max(1, fbH);
    if (!win_.thumbnailMode && win_.useMonitorBackdropWindow()) {
        win_.imageView.activeViewportSize(fbW, fbH, outOffX, outOffY, outW, outH);
        outW = std::max(1, outW);
        outH = std::max(1, outH);
    }
}

void ModalController::shutdown() {
    if (activeProgressTask_) {
        activeProgressTask_->requestCancel();
        activeProgressTask_.reset();
    }
    transferInProgress_ = false;
    active_ = false;
    validator_ = nullptr;
    onComplete_ = nullptr;
    openDropdown_ = ExplorerDropdownKind::None;
    win_.overlays.dropdown.close();
}
