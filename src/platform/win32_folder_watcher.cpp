#include "core/folder_watcher.hpp"
#include "core/file_utils.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
}

#ifdef _WIN32
bool isInternalTempFilename(const std::wstring_view filename) {
    std::wstring lower;
    lower.reserve(filename.size());
    for (const wchar_t ch : filename) {
        lower.push_back((ch >= L'A' && ch <= L'Z') ? static_cast<wchar_t>(ch + (L'a' - L'A')) : ch);
    }
    return lower.find(L".tmp.") != std::wstring::npos ||
           lower.ends_with(L".thumb.png");
}
#endif

std::string normalizeDirKey(const std::filesystem::path& path) {
    if (path.empty()) return {};
    std::string utf8 = file_utils::utf8FromPath(file_utils::resolveFullPath(path).lexically_normal());
#ifdef _WIN32
    std::replace(utf8.begin(), utf8.end(), '/', '\\');
    while (utf8.size() > 3 && utf8.back() == '\\') utf8.pop_back();
    for (char& ch : utf8) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
    }
#endif
    return utf8;
}

}  // namespace

struct FolderWatcher::Impl {
    std::mutex mutex_;
    std::filesystem::path watchedDir_;
#ifdef _WIN32
    HANDLE stopEvent_ = nullptr;
    HANDLE dirHandle_ = nullptr;
#endif
    std::thread worker_;

    std::atomic<bool> running_{false};
    std::atomic<bool> pendingChange_{false};
    std::atomic<int64_t> lastEventSteadyMs_{0};

    void runLoop(std::filesystem::path dir);
};

FolderWatcher::FolderWatcher() : impl_(std::make_unique<Impl>()) {}

FolderWatcher::~FolderWatcher() {
    stop();
}

void FolderWatcher::watch(const std::filesystem::path& dirPath) {
    if (dirPath.empty()) {
        stop();
        return;
    }
    const std::filesystem::path resolved = file_utils::resolveFullPath(dirPath);
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex_);
        if (!impl_->watchedDir_.empty() && normalizeDirKey(impl_->watchedDir_) == normalizeDirKey(resolved) &&
            impl_->worker_.joinable() && impl_->running_.load(std::memory_order_acquire)) {
            return;
        }
    }

    stop();

#ifdef _WIN32
    HANDLE stopEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEv == nullptr) return;

    {
        const std::lock_guard<std::mutex> lock(impl_->mutex_);
        impl_->watchedDir_ = resolved;
        impl_->stopEvent_ = stopEv;
    }
    impl_->pendingChange_.store(false, std::memory_order_relaxed);
    impl_->lastEventSteadyMs_.store(0, std::memory_order_relaxed);
    impl_->running_.store(true, std::memory_order_release);

    Impl* impl = impl_.get();
    try {
        impl_->worker_ = std::thread([impl, resolved]() {
            try {
                impl->runLoop(resolved);
            } catch (...) {
            }
            impl->running_.store(false, std::memory_order_release);
        });
    } catch (...) {
        impl_->running_.store(false, std::memory_order_release);
        const std::lock_guard<std::mutex> lock(impl_->mutex_);
        if (impl_->stopEvent_ != nullptr) {
            CloseHandle(impl_->stopEvent_);
            impl_->stopEvent_ = nullptr;
        }
        impl_->watchedDir_.clear();
        throw;
    }
#endif
}

void FolderWatcher::requestStop() {
#ifdef _WIN32
    const std::lock_guard<std::mutex> lock(impl_->mutex_);
    if (impl_->stopEvent_ != nullptr) {
        SetEvent(impl_->stopEvent_);
    }
#endif
}

void FolderWatcher::stop() {
#ifdef _WIN32
    requestStop();
    if (impl_->worker_.joinable()) {
        impl_->worker_.join();
    }
    impl_->running_.store(false, std::memory_order_release);
    {
        const std::lock_guard<std::mutex> lock(impl_->mutex_);
        if (impl_->stopEvent_ != nullptr) {
            CloseHandle(impl_->stopEvent_);
            impl_->stopEvent_ = nullptr;
        }
        impl_->dirHandle_ = nullptr;
        impl_->watchedDir_.clear();
    }
    impl_->pendingChange_.store(false, std::memory_order_relaxed);
#endif
}

void FolderWatcher::clearPending() {
    impl_->pendingChange_.store(false, std::memory_order_relaxed);
}

bool FolderWatcher::consumeDebouncedChange(const std::chrono::milliseconds debounce) {
    if (!impl_->pendingChange_.load(std::memory_order_acquire)) {
        return false;
    }
    const int64_t lastMs = impl_->lastEventSteadyMs_.load(std::memory_order_relaxed);
    const int64_t nowMs = steadyNowMs();
    if (nowMs - lastMs < debounce.count()) {
        return false;
    }
    return impl_->pendingChange_.exchange(false, std::memory_order_acq_rel);
}

void FolderWatcher::Impl::runLoop(std::filesystem::path dir) {
#ifdef _WIN32
    HANDLE stopEv = nullptr;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopEv = stopEvent_;
    }
    if (stopEv == nullptr) return;

    HANDLE dirH = CreateFileW(
            dir.c_str(),
            FILE_LIST_DIRECTORY,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
            nullptr);
    if (dirH == INVALID_HANDLE_VALUE) {
        return;
    }

    {
        const std::lock_guard<std::mutex> lock(mutex_);
        dirHandle_ = dirH;
    }

    HANDLE ioEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (ioEv == nullptr) {
        const std::lock_guard<std::mutex> lock(mutex_);
        dirHandle_ = nullptr;
        CloseHandle(dirH);
        return;
    }

    std::vector<uint8_t> buffer(64u * 1024u);
    constexpr DWORD FILTER = FILE_NOTIFY_CHANGE_FILE_NAME |
                             FILE_NOTIFY_CHANGE_DIR_NAME |
                             FILE_NOTIFY_CHANGE_LAST_WRITE |
                             FILE_NOTIFY_CHANGE_SIZE;

    for (;;) {
        if (WaitForSingleObject(stopEv, 0) == WAIT_OBJECT_0) {
            break;
        }

        ResetEvent(ioEv);
        OVERLAPPED ov{};
        ov.hEvent = ioEv;

        const BOOL ok = ReadDirectoryChangesW(
                dirH,
                buffer.data(),
                static_cast<DWORD>(buffer.size()),
                FALSE,
                FILTER,
                nullptr,
                &ov,
                nullptr);
        if (!ok) {
            break;
        }

        HANDLE handles[2] = {stopEv, ioEv};
        const DWORD waitRes = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
        if (waitRes != WAIT_OBJECT_0 + 1) {
            // Stop requested (WAIT_OBJECT_0) or unexpected wait result: cancel and
            // drain the pending overlapped I/O before ov/buffer leave scope or dirH closes.
            CancelIoEx(dirH, &ov);
            DWORD ignored = 0;
            GetOverlappedResult(dirH, &ov, &ignored, TRUE);
            break;
        }

        DWORD bytesReturned = 0;
        if (!GetOverlappedResult(dirH, &ov, &bytesReturned, FALSE)) {
            const DWORD err = GetLastError();
            if (err == ERROR_OPERATION_ABORTED || err == ERROR_NOTIFY_ENUM_DIR) {
                if (err == ERROR_NOTIFY_ENUM_DIR) {
                    lastEventSteadyMs_.store(steadyNowMs(), std::memory_order_relaxed);
                    pendingChange_.store(true, std::memory_order_release);
                    continue;
                }
                break;
            }
            break;
        }

        bool relevantChange = (bytesReturned == 0);  // Overflow -> rescan safely
        if (bytesReturned > 0) {
            size_t offset = 0;
            while (offset + sizeof(FILE_NOTIFY_INFORMATION) <= bytesReturned) {
                const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data() + offset);
                const size_t nameChars = info->FileNameLength / sizeof(WCHAR);
                const size_t nameBytesEnd = offset + offsetof(FILE_NOTIFY_INFORMATION, FileName) + info->FileNameLength;
                if (nameBytesEnd <= bytesReturned && nameChars > 0) {
                    const std::wstring_view filename(info->FileName, nameChars);
                    if (!isInternalTempFilename(filename)) {
                        relevantChange = true;
                        break;
                    }
                }
                if (info->NextEntryOffset == 0) break;
                offset += info->NextEntryOffset;
            }
        }

        if (relevantChange) {
            lastEventSteadyMs_.store(steadyNowMs(), std::memory_order_relaxed);
            pendingChange_.store(true, std::memory_order_release);
        }
    }

    CloseHandle(ioEv);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        dirHandle_ = nullptr;
        CloseHandle(dirH);
    }
#else
    (void)dir;
#endif
}
