#pragma once

#include "logging.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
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

struct ProgressModalHost {
    std::function<void()> open;
    std::function<void(const std::string& statusText, float fraction)> update;
    std::function<bool(int waitMs)> pumpAndCheckCancel;
    std::function<void()> close;
};

// Runs `workerFn(const std::atomic<bool>& cancelRequested)` on a background thread while
// driving an in-window Vulkan progress modal on the UI thread via `host`.
//
// `onTick(bool workerDone, bool cancelRequested)` is invoked on the UI thread every ~pollWaitMs
// (and at least once after `workerFn` finishes so callers can drain any remaining batched events).
//
// Guarantees:
// - With `showAfterMs`, work that finishes sooner never shows the modal, so quick jobs don't flash.
// - Exceptions thrown by `workerFn` are caught and logged via `app_log::logError`.
// - The background thread is always joined and the progress modal is always closed on exit.
template <typename WorkerFn, typename TickFn>
ProgressTaskResult runProgressTask(
        ProgressModalHost host,
        const std::string& title,
        const std::string& initialStatus,
        const size_t totalCount,
        WorkerFn&& workerFn,
        TickFn&& onTick,
        const int showAfterMs = 0,
        const int pollWaitMs = 15) {
    std::atomic<bool> cancelRequested{false};
    std::atomic<bool> workerDone{false};
    bool modalOpened = false;

    const auto openDialog = [&]() {
        if (modalOpened) return;
        modalOpened = true;
        if (host.open) host.open();
        if (host.update) host.update(initialStatus, 0.0f);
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

    const float denom = static_cast<float>(std::max<size_t>(1, totalCount) * 1000u);
    int lastBarPos = -1;
    std::string lastStatus = initialStatus;

    try {
        if (showAfterMs > 0) {
            const auto showAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(showAfterMs);
            while (!workerDone.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < showAt) {
                if (host.pumpAndCheckCancel && host.pumpAndCheckCancel(5)) {
                    cancelRequested.store(true, std::memory_order_relaxed);
                }
            }
            if (!workerDone.load(std::memory_order_acquire)) openDialog();
        }
        for (;;) {
            if (host.pumpAndCheckCancel && host.pumpAndCheckCancel(0)) {
                cancelRequested.store(true, std::memory_order_relaxed);
            }

            const bool doneNow = workerDone.load(std::memory_order_acquire);
            const bool cancelingNow = cancelRequested.load(std::memory_order_relaxed);
            ProgressTickUpdate upd = onTick(doneNow, cancelingNow);

            bool changed = false;
            if (!cancelingNow && !upd.statusText.empty() && upd.statusText != lastStatus) {
                lastStatus = upd.statusText;
                changed = true;
            }
            if (upd.barPos >= 0 && upd.barPos != lastBarPos) {
                lastBarPos = upd.barPos;
                changed = true;
            }
            if (modalOpened && changed && host.update) {
                const float frac = (lastBarPos >= 0)
                        ? std::clamp(static_cast<float>(lastBarPos) / denom, 0.0f, 1.0f)
                        : 0.0f;
                host.update(lastStatus, frac);
            }

            if (doneNow && !upd.hasMoreEvents) {
                break;
            }
            if (host.pumpAndCheckCancel && host.pumpAndCheckCancel(pollWaitMs)) {
                cancelRequested.store(true, std::memory_order_relaxed);
            }
        }
    } catch (...) {
        cancelRequested.store(true, std::memory_order_relaxed);
        if (worker.joinable()) {
            worker.join();
        }
        if (modalOpened && host.close) host.close();
        throw;
    }

    if (worker.joinable()) {
        worker.join();
    }
    const bool cancelled = cancelRequested.load(std::memory_order_relaxed);
    if (modalOpened && host.close) {
        host.close();
    }
    return ProgressTaskResult{cancelled};
}
