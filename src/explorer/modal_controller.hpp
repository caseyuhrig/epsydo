#pragma once

#include "explorer/explorer_types.hpp"
#include "ui/modal_dialog.hpp"
#include "platform/platform.hpp"
#include "core/progress_task.hpp"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

struct ExplorerWindow;

// Owns modal dialog state, toast notifications, async progress tasks, and dropdown/popup state
// for an ExplorerWindow.
class ModalController {
public:
    using CompleteFn = std::function<void(bool accepted, std::string inputText, bool checkboxChecked)>;

    explicit ModalController(ExplorerWindow& win) : win_(win) {}

    bool isActive() const { return active_; }
    bool isTransferInProgress() const { return transferInProgress_; }
    bool hasActiveProgressTask() const { return activeProgressTask_ != nullptr; }

    ModalDialogState& state() { return state_; }
    const ModalDialogState& state() const { return state_; }
    ModalDialogLayout& layout() { return layout_; }
    const ModalDialogLayout& layout() const { return layout_; }
    void clearLayout() { layout_ = {}; }

    ExplorerDropdownKind openDropdown() const { return openDropdown_; }

    static platform::ToastSoundKind soundKindForTone(ModalTone tone);

    void showToast(
            const std::string& title,
            const std::string& message = {},
            ModalTone tone = ModalTone::Info,
            int holdMs = 2000,
            bool playChime = true);
    void dismissToast();
    bool isToastAnimating() const;
    void tickToastTimer();

    void tryConfirmActiveModal();
    void openModalDialog(
            ModalDialogConfig cfg,
            std::function<std::string(const std::string&)> validator = nullptr,
            CompleteFn onComplete = nullptr);
    void openConfirmModal(
            ModalTone tone,
            const std::string& title,
            const std::string& message,
            const std::string& confirmLabel,
            const std::string& cancelLabel = "Cancel",
            std::function<void(bool accepted)> onComplete = nullptr,
            ModalDefaultButton defaultButton = ModalDefaultButton::Confirm,
            ModalConfirmStyle confirmStyle = ModalConfirmStyle::Neutral);
    void promptRemoveMissingPinnedNavLink(const platform::NavNode& node);
    void openInputModal(
            ModalTone tone,
            const std::string& title,
            const std::string& message,
            const std::string& initialValue,
            bool selectStemOnly,
            const std::string& confirmLabel,
            std::function<std::string(const std::string&)> validator = nullptr,
            std::function<void(std::optional<std::string>)> onComplete = nullptr);

    ProgressModalHost makeProgressModalHost(
            ModalTone tone,
            const std::string& title,
            const std::string& initialStatus);
    void startProgressTask(
            ModalTone tone,
            const std::string& title,
            const std::string& initialStatus,
            size_t totalCount,
            ActiveProgressTask::WorkerFn workerFn,
            ActiveProgressTask::TickFn onTick,
            ActiveProgressTask::CompleteFn onComplete,
            int showAfterMs = 0);
    void tick();

    void closeDropdown();
    void setOpenDropdown(ExplorerDropdownKind kind);
    void closeContextMenu();
    void contextMenuUiBounds(int& outOffX, int& outOffY, int& outW, int& outH) const;

    void shutdown();

private:
    ExplorerWindow& win_;
    bool active_ = false;
    ModalDialogState state_;
    ModalDialogLayout layout_;
    std::function<std::string(const std::string&)> validator_;
    CompleteFn onComplete_;
    std::chrono::steady_clock::time_point caretEpoch_{};
    bool lastCaretVisible_ = true;
    std::unique_ptr<ActiveProgressTask> activeProgressTask_;
    bool transferInProgress_ = false;
    ExplorerDropdownKind openDropdown_ = ExplorerDropdownKind::None;
};
