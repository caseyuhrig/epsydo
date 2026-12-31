#pragma once

#include "core/logging.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <exception>
#include <functional>
#include <string>
#include <thread>
#include <utility>

struct ProgressTickUpdate {
    std::string statusText;     // Non-empty to update the dialog status label
    int barPos = -1;            // >= 0 (0..totalCount*1000) to update the progress bar; < 0 leaves unchanged
    bool hasMoreEvents = false; // If true, keep ticking even after workerDone until drained
};

struct ProgressModalHost {
    std::function<void()> open;
    std::function<void(const std::string& statusText, float fraction)> update;
    // Non-blocking poll: returns true if the user requested cancel or the window is closing.
    std::function<bool()> checkCancel;
    std::function<void()> close;
};

// Runs `workerFn(const std::atomic<bool>& cancelRequested)` on a background thread while
// driving an in-window Vulkan progress modal cooperatively from the main event loop via `tick()`.
//
// Guarantees:
// - Never spins a nested event loop or blocks sibling windows.
// - With `showAfterMs`, work that finishes sooner never shows the modal, so quick jobs don't flash.
// - Exceptions thrown by `workerFn` are caught and logged via `app_log::logError`.
// - The background thread is always joined and the progress modal is always closed on exit or destroy.
class ActiveProgressTask {
public:
    using WorkerFn = std::function<void(const std::atomic<bool>& cancelRequested)>;
    using TickFn = std::function<ProgressTickUpdate(bool workerDone, bool cancelRequested)>;
    using CompleteFn = std::function<void(bool cancelled)>;

    ActiveProgressTask(
            ProgressModalHost host,
            std::string title,
            std::string initialStatus,
            const size_t totalCount,
            WorkerFn workerFn,
            TickFn onTick,
            CompleteFn onComplete,
            const int showAfterMs = 0)
            : host_(std::move(host)),
              title_(std::move(title)),
              initialStatus_(std::move(initialStatus)),
              lastStatus_(initialStatus_),
              denom_(static_cast<float>(std::max<size_t>(1, totalCount) * 1000u)),
              onTick_(std::move(onTick)),
              onComplete_(std::move(onComplete)),
              showAfterMs_(showAfterMs),
              showAt_(std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(0, showAfterMs))) {
        if (showAfterMs_ <= 0) {
            openDialog();
        }
        worker_ = std::thread([this, fn = std::move(workerFn)]() {
            try {
                if (fn) fn(cancelRequested_);
            } catch (const std::exception& e) {
                app_log::logError(title_ + " worker exception: " + e.what());
            } catch (...) {
                app_log::logError(title_ + " worker unknown exception");
            }
            workerDone_.store(true, std::memory_order_release);
        });
    }

    ~ActiveProgressTask() {
        cancelRequested_.store(true, std::memory_order_relaxed);
        if (worker_.joinable()) {
            worker_.join();
        }
        if (modalOpened_ && !closed_ && host_.close) {
            closed_ = true;
            host_.close();
        }
    }

    ActiveProgressTask(const ActiveProgressTask&) = delete;
    ActiveProgressTask& operator=(const ActiveProgressTask&) = delete;

    void requestCancel() {
        cancelRequested_.store(true, std::memory_order_relaxed);
    }

    bool wasCancelled() const {
        return cancelRequested_.load(std::memory_order_relaxed);
    }

    bool isFinished() const {
        return finished_;
    }

    CompleteFn takeOnComplete() {
        return std::move(onComplete_);
    }

    // Advances the task cooperatively on the UI thread. Returns true once finished (worker joined
    // and modal closed); caller should then destroy the task and run takeOnComplete().
    bool tick() {
        if (finished_) return true;

        if (host_.checkCancel && host_.checkCancel()) {
            cancelRequested_.store(true, std::memory_order_relaxed);
        }

        const bool doneNow = workerDone_.load(std::memory_order_acquire);
        const bool cancelingNow = cancelRequested_.load(std::memory_order_relaxed);

        if (!modalOpened_ && !doneNow && std::chrono::steady_clock::now() >= showAt_) {
            openDialog();
        }

        ProgressTickUpdate upd;
        if (onTick_) {
            upd = onTick_(doneNow, cancelingNow);
        }

        bool changed = false;
        if (!cancelingNow && !upd.statusText.empty() && upd.statusText != lastStatus_) {
            lastStatus_ = upd.statusText;
            changed = true;
        }
        if (upd.barPos >= 0 && upd.barPos != lastBarPos_) {
            lastBarPos_ = upd.barPos;
            changed = true;
        }
        if (modalOpened_ && changed && host_.update) {
            const float frac = (lastBarPos_ >= 0)
                    ? std::clamp(static_cast<float>(lastBarPos_) / denom_, 0.0f, 1.0f)
                    : 0.0f;
            host_.update(lastStatus_, frac);
        }

        if (doneNow && !upd.hasMoreEvents) {
            if (worker_.joinable()) {
                worker_.join();
            }
            if (modalOpened_ && !closed_ && host_.close) {
                closed_ = true;
                host_.close();
            }
            finished_ = true;
            return true;
        }
        return false;
    }

private:
    void openDialog() {
        if (modalOpened_) return;
        modalOpened_ = true;
        if (host_.open) host_.open();
        if (host_.update) host_.update(initialStatus_, 0.0f);
    }

    ProgressModalHost host_;
    std::string title_;
    std::string initialStatus_;
    std::string lastStatus_;
    float denom_ = 1000.0f;
    TickFn onTick_;
    CompleteFn onComplete_;
    int showAfterMs_ = 0;
    std::chrono::steady_clock::time_point showAt_{};
    std::atomic<bool> cancelRequested_{false};
    std::atomic<bool> workerDone_{false};
    std::thread worker_;
    int lastBarPos_ = -1;
    bool modalOpened_ = false;
    bool closed_ = false;
    bool finished_ = false;
};
