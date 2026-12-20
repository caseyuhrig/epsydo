#include "folder_watcher.h"
#include "folder_index.h"
#include "image_io.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <string>
#include <vector>

namespace {

int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string normalizeDirKey(const std::filesystem::path& path) {
    if (path.empty()) return {};
    std::string utf8 = utf8FromPath(resolveFullPath(path).lexically_normal());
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

FolderWatcher::~FolderWatcher() {
    stop();
}

void FolderWatcher::watch(const std::filesystem::path& dirPath) {
    if (dirPath.empty()) {
        stop();
        return;
    }
    const std::filesystem::path resolved = resolveFullPath(dirPath);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!watchedDir_.empty() && normalizeDirKey(watchedDir_) == normalizeDirKey(resolved) &&
            worker_.joinable() && running_.load(std::memory_order_acquire)) {
            return;
        }
    }

    stop();

#ifdef _WIN32
    HANDLE stopEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEv == nullptr) return;

    {
        const std::lock_guard<std::mutex> lock(mutex_);
        watchedDir_ = resolved;
        stopEvent_ = stopEv;
    }
    pendingChange_.store(false, std::memory_order_relaxed);
    lastEventSteadyMs_.store(0, std::memory_order_relaxed);
    running_.store(true, std::memory_order_release);

    try {
        worker_ = std::thread([this, resolved]() {
            try {
                runLoop(resolved);
            } catch (...) {
            }
            running_.store(false, std::memory_order_release);
        });
    } catch (...) {
        running_.store(false, std::memory_order_release);
        throw;
    }
#endif
}

void FolderWatcher::requestStop() {
#ifdef _WIN32
    HANDLE stopEv = nullptr;
    HANDLE dirH = nullptr;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopEv = static_cast<HANDLE>(stopEvent_);
        dirH = static_cast<HANDLE>(dirHandle_);
    }
    if (stopEv != nullptr) {
        SetEvent(stopEv);
    }
    if (dirH != nullptr && dirH != INVALID_HANDLE_VALUE) {
        CancelIoEx(dirH, nullptr);
    }
#endif
}

void FolderWatcher::stop() {
#ifdef _WIN32
    requestStop();
    if (worker_.joinable()) {
        worker_.join();
    }
    running_.store(false, std::memory_order_release);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (stopEvent_ != nullptr) {
            CloseHandle(static_cast<HANDLE>(stopEvent_));
            stopEvent_ = nullptr;
        }
        dirHandle_ = nullptr;
        watchedDir_.clear();
    }
    pendingChange_.store(false, std::memory_order_relaxed);
#endif
}

void FolderWatcher::clearPending() {
    pendingChange_.store(false, std::memory_order_relaxed);
}

bool FolderWatcher::consumeDebouncedChange(const std::chrono::milliseconds debounce) {
    if (!pendingChange_.load(std::memory_order_acquire)) {
        return false;
    }
    const int64_t lastMs = lastEventSteadyMs_.load(std::memory_order_relaxed);
    const int64_t nowMs = steadyNowMs();
    if (nowMs - lastMs < debounce.count()) {
        return false;
    }
    return pendingChange_.exchange(false, std::memory_order_acq_rel);
}

void FolderWatcher::runLoop(std::filesystem::path dir) {
#ifdef _WIN32
    HANDLE stopEv = nullptr;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stopEv = static_cast<HANDLE>(stopEvent_);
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
        if (waitRes == WAIT_OBJECT_0) {
            CancelIoEx(dirH, &ov);
            DWORD dummy = 0;
            GetOverlappedResult(dirH, &ov, &dummy, TRUE);
            break;
        }
        if (waitRes != WAIT_OBJECT_0 + 1) {
            CancelIoEx(dirH, &ov);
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

        bool relevantImageChange = (bytesReturned == 0);  // Overflow -> rescan safely
        if (bytesReturned > 0) {
            size_t offset = 0;
            while (offset + sizeof(FILE_NOTIFY_INFORMATION) <= bytesReturned) {
                const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer.data() + offset);
                const size_t nameChars = info->FileNameLength / sizeof(WCHAR);
                const size_t nameBytesEnd = offset + offsetof(FILE_NOTIFY_INFORMATION, FileName) + info->FileNameLength;
                if (nameBytesEnd <= bytesReturned && nameChars > 0) {
                    const std::wstring filename(info->FileName, nameChars);
                    const std::filesystem::path namePath(filename);
                    std::error_code dirEc;
                    const bool isDir = std::filesystem::is_directory(dir / namePath, dirEc) && !dirEc;
                    if (FolderIndex::isSupportedImageExtension(namePath) ||
                        isDir ||
                        namePath.extension().empty()) {
                        relevantImageChange = true;
                        break;
                    }
                }
                if (info->NextEntryOffset == 0) break;
                offset += info->NextEntryOffset;
            }
        }

        if (relevantImageChange) {
            lastEventSteadyMs_.store(steadyNowMs(), std::memory_order_relaxed);
            pendingChange_.store(true, std::memory_order_release);
        }
    }

    CloseHandle(ioEv);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        dirHandle_ = nullptr;
    }
    CloseHandle(dirH);
#else
    (void)dir;
#endif
}
