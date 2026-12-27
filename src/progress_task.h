#pragma once

#include "logging.h"
#include "platform.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <string>
#include <thread>

struct ProgressTickUpdate {
    std::string statusText;     // Non-empty to update the dialog status label
    int barPos = -1;            // >= 0 (0..totalCount*1000) to update the progress bar; < 0 leaves unchanged
    bool hasMoreEvents = false; // If true, keep pumping even after workerDone until drained
};

struct ProgressTaskResult {
    bool cancelled = false;
};

// Runs `workerFn(const std::atomic<bool>& cancelRequested)` on a background thread while
// driving a native progress dialog on the UI thread via `windowHost`.
//
// `onTick(bool workerDone, bool cancelRequested)` is invoked on the UI thread every ~pollWaitMs
// (and at least once after `workerFn` finishes so callers can drain any remaining batched events).
//
// Guarantees:
// - With `showAfterMs`, work that finishes sooner never shows the dialog, so quick jobs don't flash a window.
// - Exceptions thrown by `workerFn` are caught and logged via `app_log::logError`.
// - The background thread is always joined and the progress dialog is always closed on exit.
template <typename WorkerFn, typename TickFn>
ProgressTaskResult runProgressTask(
        platform::WindowHost& windowHost,
        const platform::Rect& monitorRect,
        const std::string& title,
        const std::string& initialStatus,
        const size_t totalCount,
        WorkerFn&& workerFn,
        TickFn&& onTick,
        const int showAfterMs = 0,
        const int pollWaitMs = 15) {
    std::atomic<bool> cancelRequested{false};
    std::atomic<bool> workerDone{false};

    const auto openDialog = [&]() {
        windowHost.openProgressDialog(monitorRect, title, totalCount, cancelRequested);
        if (!initialStatus.empty()) {
            windowHost.updateProgressDialog(initialStatus, 0);
        }
    };
    if (showAfterMs <= 0) openDialog();

    std::thread worker([&]() {
        try {
            workerFn(cancelRequested);
        } catch (const std::exception& e) {
            app_log::logError(title + " worker exception: " + e.what());
        } catch (...) {
            app_log::logError(title + " worker unknown exception");
        }
        workerDone.store(true, std::memory_order_release);
    });

    int lastBarPos = -1;
    std::string lastStatus = initialStatus;

    try {
        if (showAfterMs > 0) {
            const auto showAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(showAfterMs);
            while (!workerDone.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < showAt) {
                windowHost.pumpDialogEvents(5);
            }
            if (!workerDone.load(std::memory_order_acquire)) openDialog();
        }
        for (;;) {
            windowHost.pumpDialogEvents(0);

            const bool doneNow = workerDone.load(std::memory_order_acquire);
            const bool cancelingNow = cancelRequested.load(std::memory_order_relaxed);
            ProgressTickUpdate upd = onTick(doneNow, cancelingNow);

            std::string statusToSend;
            if (!cancelingNow && !upd.statusText.empty() && upd.statusText != lastStatus) {
                lastStatus = upd.statusText;
                statusToSend = upd.statusText;
            }
            int barToSend = -1;
            if (upd.barPos >= 0 && upd.barPos != lastBarPos) {
                lastBarPos = upd.barPos;
                barToSend = upd.barPos;
            }
            if (!statusToSend.empty() || barToSend >= 0) {
                windowHost.updateProgressDialog(statusToSend, barToSend);
            }

            if (doneNow && !upd.hasMoreEvents) {
                break;
            }
            windowHost.pumpDialogEvents(pollWaitMs);
        }
    } catch (...) {
        cancelRequested.store(true, std::memory_order_relaxed);
        if (worker.joinable()) {
            worker.join();
        }
        windowHost.closeProgressDialog();
        throw;
    }

    if (worker.joinable()) {
        worker.join();
    }
    const bool cancelled = cancelRequested.load(std::memory_order_relaxed);
    windowHost.closeProgressDialog();
    return ProgressTaskResult{cancelled};
}
