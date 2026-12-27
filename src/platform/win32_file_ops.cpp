#include "../platform.h"
#include "../file_utils.h"
#include "../image_io.h"
#include "win32_internal.h"
#include "win32_raii.h"

#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef FOFX_RECYCLEONDELETE
#define FOFX_RECYCLEONDELETE 0x00080000
#endif

namespace platform {

namespace {

using Microsoft::WRL::ComPtr;
using win32_internal::ScopedComSta;
using win32_internal::UniqueCoTaskMem;
using win32_internal::UniqueHandle;

class ScopedClipboard {
public:
    explicit ScopedClipboard(HWND owner) noexcept : open_(OpenClipboard(owner) != FALSE) {}
    ~ScopedClipboard() {
        if (open_) CloseClipboard();
    }
    ScopedClipboard(const ScopedClipboard&) = delete;
    ScopedClipboard& operator=(const ScopedClipboard&) = delete;
    explicit operator bool() const noexcept { return open_; }

private:
    bool open_ = false;
};

class UniqueGlobalMem {
public:
    UniqueGlobalMem() = default;
    explicit UniqueGlobalMem(HGLOBAL mem) noexcept : mem_(mem) {}
    ~UniqueGlobalMem() { reset(); }

    UniqueGlobalMem(const UniqueGlobalMem&) = delete;
    UniqueGlobalMem& operator=(const UniqueGlobalMem&) = delete;

    void reset(HGLOBAL mem = nullptr) noexcept {
        if (mem_ != nullptr) {
            GlobalFree(mem_);
        }
        mem_ = mem;
    }

    HGLOBAL release() noexcept { return std::exchange(mem_, nullptr); }
    HGLOBAL get() const noexcept { return mem_; }
    explicit operator bool() const noexcept { return mem_ != nullptr; }

private:
    HGLOBAL mem_ = nullptr;
};

struct UniqueBCryptAlg {
    BCRYPT_ALG_HANDLE handle = nullptr;
    ~UniqueBCryptAlg() {
        if (handle != nullptr) BCryptCloseAlgorithmProvider(handle, 0);
    }
    UniqueBCryptAlg() = default;
    UniqueBCryptAlg(const UniqueBCryptAlg&) = delete;
    UniqueBCryptAlg& operator=(const UniqueBCryptAlg&) = delete;
};

struct UniqueBCryptHash {
    BCRYPT_HASH_HANDLE handle = nullptr;
    ~UniqueBCryptHash() {
        if (handle != nullptr) BCryptDestroyHash(handle);
    }
    UniqueBCryptHash() = default;
    UniqueBCryptHash(const UniqueBCryptHash&) = delete;
    UniqueBCryptHash& operator=(const UniqueBCryptHash&) = delete;
};

DWORD CALLBACK moveFileProgressCallback(
        LARGE_INTEGER totalFileSize,
        LARGE_INTEGER totalBytesTransferred,
        LARGE_INTEGER,
        LARGE_INTEGER,
        DWORD,
        DWORD,
        HANDLE,
        HANDLE,
        LPVOID lpData) {
    auto* ctx = static_cast<MoveProgressCallbacks*>(lpData);
    if (ctx != nullptr) {
        if (ctx->cancelRequested != nullptr && ctx->cancelRequested->load(std::memory_order_relaxed)) {
            return PROGRESS_CANCEL;
        }
        if (ctx->subProgress0To1000 != nullptr && totalFileSize.QuadPart > 0) {
            const double frac = std::clamp(
                    static_cast<double>(totalBytesTransferred.QuadPart) /
                    static_cast<double>(totalFileSize.QuadPart),
                    0.0, 1.0);
            ctx->subProgress0To1000->store(static_cast<int>(std::lround(frac * 1000.0)), std::memory_order_relaxed);
        }
    }
    return PROGRESS_CONTINUE;
}

std::wstring normalizeWinPathKey(std::wstring s) {
    if (s.rfind(L"\\\\?\\", 0) == 0) {
        s.erase(0, 4);
    }
    for (wchar_t& ch : s) {
        if (ch == L'/') ch = L'\\';
    }
    while (s.size() > 1 && s.back() == L'\\') {
        if (s.size() == 3 && s[1] == L':') break;
        s.pop_back();
    }
    if (!s.empty()) {
        CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
    }
    return s;
}

std::string recycleErrorText(const RecycleOutcome outcome, const std::filesystem::path& path) {
    if (outcome == RecycleOutcome::Recycled) return {};
    if (outcome == RecycleOutcome::NoRecycleBin) {
        return "Not deleted, because the Recycle Bin is not available for: " + utf8FromPath(path);
    }
    return "Could not move to Recycle Bin: " + utf8FromPath(path);
}

class RecycleProgressSink final : public IFileOperationProgressSink {
public:
    RecycleProgressSink(
            const std::vector<std::filesystem::path>& originalPaths,
            const std::vector<std::filesystem::path>& resolvedPaths,
            const std::unordered_map<std::wstring, size_t>& pathToIndex,
            std::vector<uint8_t>& reported,
            const BatchRecycleCallbacks& callbacks)
        : originalPaths_(originalPaths),
          resolvedPaths_(resolvedPaths),
          pathToIndex_(pathToIndex),
          reported_(reported),
          callbacks_(callbacks) {}

    IFACEMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (ppv == nullptr) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IFileOperationProgressSink) {
            *ppv = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    IFACEMETHODIMP_(ULONG) AddRef() override {
        return static_cast<ULONG>(refCount_.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    IFACEMETHODIMP_(ULONG) Release() override {
        const ULONG next = static_cast<ULONG>(refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (next == 0) delete this;
        return next;
    }

    IFACEMETHODIMP StartOperations() override { return S_OK; }
    IFACEMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    IFACEMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return S_OK; }
    IFACEMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP ResetTimer() override { return S_OK; }
    IFACEMETHODIMP PauseTimer() override { return S_OK; }
    IFACEMETHODIMP ResumeTimer() override { return S_OK; }

    IFACEMETHODIMP UpdateProgress(UINT, UINT) override {
        return isCancelled() ? E_ABORT : S_OK;
    }

    IFACEMETHODIMP PreDeleteItem(const DWORD flags, IShellItem* psiItem) override {
        if (isCancelled()) return E_ABORT;
        if ((flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) == 0) {
            // Windows clears this flag when the item can't be recycled and would be deleted for good.
            // Returning an error stops this item and everything queued after it.
            blockedPermanentDelete_ = true;
            return E_ABORT;
        }
        const size_t idx = resolveIndex(psiItem);
        if (idx < originalPaths_.size() && callbacks_.onItemStarting) {
            callbacks_.onItemStarting(idx, originalPaths_[idx]);
        }
        return S_OK;
    }

    IFACEMETHODIMP PostDeleteItem(DWORD, IShellItem* psiItem, const HRESULT hrDelete, IShellItem*) override {
        const size_t idx = resolveIndex(psiItem);
        if (idx < originalPaths_.size() && !reported_[idx]) {
            reported_[idx] = 1;
            const RecycleOutcome outcome =
                    SUCCEEDED(hrDelete) ? outcomeFor(resolvedPaths_[idx]) : failureOutcome();
            if (callbacks_.onItemFinished) {
                callbacks_.onItemFinished(
                        idx, originalPaths_[idx], outcome, recycleErrorText(outcome, resolvedPaths_[idx]));
            }
        }
        return isCancelled() ? E_ABORT : S_OK;
    }

    // What happened to an item, judged by whether it is still there.
    RecycleOutcome outcomeFor(const std::filesystem::path& path) const {
        return file_utils::pathEntryExists(path) ? failureOutcome() : RecycleOutcome::Recycled;
    }

private:
    bool isCancelled() const {
        return callbacks_.cancelRequested != nullptr &&
               callbacks_.cancelRequested->load(std::memory_order_relaxed);
    }

    RecycleOutcome failureOutcome() const {
        return blockedPermanentDelete_ ? RecycleOutcome::NoRecycleBin : RecycleOutcome::Failed;
    }

    size_t resolveIndex(IShellItem* psiItem) const {
        if (psiItem == nullptr) return static_cast<size_t>(-1);
        UniqueCoTaskMem<PWSTR> rawPath;
        if (FAILED(psiItem->GetDisplayName(SIGDN_FILESYSPATH, rawPath.put())) || !rawPath) {
            return static_cast<size_t>(-1);
        }
        const std::wstring key = normalizeWinPathKey(std::wstring(rawPath.get()));
        if (const auto it = pathToIndex_.find(key); it != pathToIndex_.end()) {
            return it->second;
        }
        return static_cast<size_t>(-1);
    }

    std::atomic<long> refCount_{1};
    bool blockedPermanentDelete_ = false;
    const std::vector<std::filesystem::path>& originalPaths_;
    const std::vector<std::filesystem::path>& resolvedPaths_;
    const std::unordered_map<std::wstring, size_t>& pathToIndex_;
    std::vector<uint8_t>& reported_;
    const BatchRecycleCallbacks& callbacks_;
};

}  // namespace

// ---- Clipboard ----

bool copyTextToClipboard(GLFWwindow* window, const std::string& utf8Text) {
    const std::wstring text = win32_internal::utf8ToWide(utf8Text);
    ScopedClipboard clip(win32_internal::hwndOf(window));
    if (!clip) return false;
    EmptyClipboard();

    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    UniqueGlobalMem mem(GlobalAlloc(GMEM_MOVEABLE, bytes));
    if (!mem) return false;

    void* dst = GlobalLock(mem.get());
    if (dst == nullptr) return false;
    std::memcpy(dst, text.c_str(), bytes);
    GlobalUnlock(mem.get());

    if (SetClipboardData(CF_UNICODETEXT, mem.get()) == nullptr) {
        return false;
    }
    (void)mem.release();  // Ownership transferred to the clipboard.
    return true;
}

bool copyRgbaImageToClipboard(GLFWwindow* window, const uint8_t* rgba, const int width, const int height) {
    if (rgba == nullptr || width <= 0 || height <= 0) return false;
    const size_t pixelBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    const size_t totalBytes = sizeof(BITMAPINFOHEADER) + pixelBytes;
    UniqueGlobalMem mem(GlobalAlloc(GMEM_MOVEABLE, totalBytes));
    if (!mem) return false;

    auto* base = static_cast<uint8_t*>(GlobalLock(mem.get()));
    if (base == nullptr) return false;

    BITMAPINFOHEADER header{};
    header.biSize = sizeof(BITMAPINFOHEADER);
    header.biWidth = width;
    header.biHeight = height;  // Bottom-up 32-bit BGRA DIB
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    header.biSizeImage = static_cast<DWORD>(pixelBytes);
    std::memcpy(base, &header, sizeof(header));

    uint8_t* dstPixels = base + sizeof(header);
    const size_t rowBytes = static_cast<size_t>(width) * 4u;
    for (int y = 0; y < height; y++) {
        const uint8_t* srcRow = rgba + static_cast<size_t>(height - 1 - y) * rowBytes;
        uint8_t* dstRow = dstPixels + static_cast<size_t>(y) * rowBytes;
        for (int x = 0; x < width; x++) {
            const size_t o = static_cast<size_t>(x) * 4u;
            dstRow[o + 0] = srcRow[o + 2];  // B
            dstRow[o + 1] = srcRow[o + 1];  // G
            dstRow[o + 2] = srcRow[o + 0];  // R
            dstRow[o + 3] = srcRow[o + 3];  // A
        }
    }
    GlobalUnlock(mem.get());

    ScopedClipboard clip(win32_internal::hwndOf(window));
    if (!clip) return false;
    EmptyClipboard();
    if (SetClipboardData(CF_DIB, mem.get()) == nullptr) {
        return false;
    }
    (void)mem.release();  // Ownership transferred to the clipboard.
    return true;
}

// ---- Folder Picker & Filesystem Operations ----

std::optional<std::filesystem::path> createNewSubfolder(const std::filesystem::path& parentDir) {
    if (parentDir.empty()) return std::nullopt;
    std::error_code ec;
    for (int idx = 1; idx < 1000; idx++) {
        const std::wstring name = (idx == 1)
                ? L"New folder"
                : (L"New folder (" + std::to_wstring(idx) + L")");
        const std::filesystem::path candidate = parentDir / name;
        if (!std::filesystem::exists(candidate, ec) && !ec) {
            if (std::filesystem::create_directory(candidate, ec) && !ec) {
                return candidate;
            }
            return std::nullopt;
        }
        ec.clear();
    }
    return std::nullopt;
}

bool replaceFileAtomic(const std::filesystem::path& tempPath, const std::filesystem::path& targetPath) {
    if (!MoveFileExW(tempPath.c_str(), targetPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::error_code ec;
        std::filesystem::remove(tempPath, ec);
        return false;
    }
    return true;
}

std::optional<std::filesystem::path> pickFolderDialog(
        GLFWwindow* ownerWindow, const std::string& title, const std::string& okButtonLabel) {
    ScopedComSta com;
    if (!com.ok()) return std::nullopt;

    std::optional<std::filesystem::path> selected;
    ComPtr<IFileOpenDialog> dialog;
    if (SUCCEEDED(CoCreateInstance(
            CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))) &&
        dialog) {
        DWORD options = 0;
        if (SUCCEEDED(dialog->GetOptions(&options))) {
            dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        const std::wstring wTitle = win32_internal::utf8ToWide(title);
        const std::wstring wOk = win32_internal::utf8ToWide(okButtonLabel);
        if (!wTitle.empty()) dialog->SetTitle(wTitle.c_str());
        if (!wOk.empty()) dialog->SetOkButtonLabel(wOk.c_str());

        if (SUCCEEDED(dialog->Show(win32_internal::hwndOf(ownerWindow)))) {
            ComPtr<IShellItem> item;
            if (SUCCEEDED(dialog->GetResult(&item)) && item) {
                UniqueCoTaskMem<PWSTR> folderPath;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, folderPath.put())) && folderPath) {
                    selected = std::filesystem::path(folderPath.get());
                }
            }
        }
    }
    return selected;
}

MoveFileOutcome moveFilePreservingTimestamps(
        const std::filesystem::path& src,
        const std::filesystem::path& destDir,
        std::filesystem::path& finalDest,
        std::string& errorOut,
        MoveProgressCallbacks* progress) {
    if (progress != nullptr && progress->cancelRequested != nullptr &&
        progress->cancelRequested->load(std::memory_order_relaxed)) {
        return MoveFileOutcome::Cancelled;
    }

    std::error_code ec;
    if (!std::filesystem::exists(src, ec) || ec) {
        return MoveFileOutcome::Missing;
    }

    WIN32_FILE_ATTRIBUTE_DATA attr{};
    const bool hasTimes = GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &attr) != 0;

    std::filesystem::path candidate = destDir / src.filename();
    if (std::filesystem::exists(candidate, ec) && !ec) {
        std::error_code eqEc;
        if (std::filesystem::equivalent(src, candidate, eqEc) && !eqEc) {
            finalDest = src;
            return MoveFileOutcome::Moved;
        }
        const std::wstring stem = src.stem().wstring();
        const std::wstring ext = src.extension().wstring();
        for (int suffix = 1; suffix < 100000; suffix++) {
            std::filesystem::path next = destDir / (stem + L" (" + std::to_wstring(suffix) + L")" + ext);
            std::error_code nextEc;
            if (!std::filesystem::exists(next, nextEc) && !nextEc) {
                candidate = std::move(next);
                break;
            }
        }
    }

    if (progress != nullptr && progress->subProgress0To1000 != nullptr) {
        progress->subProgress0To1000->store(0, std::memory_order_relaxed);
    }

    const BOOL ok = MoveFileWithProgressW(
            src.c_str(),
            candidate.c_str(),
            progress != nullptr ? moveFileProgressCallback : nullptr,
            progress,
            MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH);
    if (!ok) {
        const DWORD err = GetLastError();
        if (err == ERROR_REQUEST_ABORTED ||
            (progress != nullptr && progress->cancelRequested != nullptr &&
             progress->cancelRequested->load(std::memory_order_relaxed))) {
            return MoveFileOutcome::Cancelled;
        }
        errorOut = "MoveFileWithProgressW failed (" + std::to_string(err) + ") for " + utf8FromPath(src);
        return MoveFileOutcome::Failed;
    }

    if (hasTimes) {
        UniqueHandle hFile(CreateFileW(
                candidate.c_str(),
                FILE_WRITE_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr));
        if (hFile) {
            SetFileTime(hFile.get(), &attr.ftCreationTime, &attr.ftLastAccessTime, &attr.ftLastWriteTime);
        }
    }

    if (progress != nullptr && progress->subProgress0To1000 != nullptr) {
        progress->subProgress0To1000->store(1000, std::memory_order_relaxed);
    }
    finalDest = std::move(candidate);
    return MoveFileOutcome::Moved;
}

RecycleOutcome recycleFileToTrash(
        GLFWwindow* ownerWindow, const std::filesystem::path& filePath, std::string& errorOut) {
    RecycleOutcome result = RecycleOutcome::Failed;
    if (filePath.empty()) return result;
    BatchRecycleCallbacks callbacks;
    callbacks.onItemFinished = [&](size_t, const std::filesystem::path&, const RecycleOutcome outcome,
                                   const std::string& error) {
        result = outcome;
        errorOut = error;
    };
    recycleFilesToTrash(ownerWindow, {filePath}, callbacks);
    return result;
}

void recycleFilesToTrash(
        GLFWwindow* ownerWindow,
        const std::vector<std::filesystem::path>& filePaths,
        const BatchRecycleCallbacks& callbacks) {
    if (filePaths.empty()) return;

    const auto isCancelled = [&]() {
        return callbacks.cancelRequested != nullptr &&
               callbacks.cancelRequested->load(std::memory_order_relaxed);
    };

    const size_t total = filePaths.size();
    std::vector<std::filesystem::path> resolvedPaths(total);
    std::vector<uint8_t> reported(total, 0);
    std::unordered_map<std::wstring, size_t> pathToIndex;
    pathToIndex.reserve(total);
    bool hasDirectory = false;

    // Group existing files by parent directory so each folder becomes a single IShellItemArray.
    struct DirGroup {
        std::filesystem::path dirPath;
        std::vector<size_t> indices;
    };
    std::vector<DirGroup> groups;
    std::unordered_map<std::wstring, size_t> dirKeyToGroup;

    for (size_t i = 0; i < total; i++) {
        if (isCancelled()) return;
        resolvedPaths[i] = resolveFullPathKeepLink(filePaths[i]);
        if (resolvedPaths[i].empty() || !file_utils::pathEntryExists(resolvedPaths[i])) {
            reported[i] = 1;
            if (callbacks.onItemFinished) {
                callbacks.onItemFinished(i, filePaths[i], RecycleOutcome::Recycled, {});
            }
            continue;
        }
        std::error_code ec;
        hasDirectory = hasDirectory || std::filesystem::is_directory(resolvedPaths[i], ec);
        pathToIndex[normalizeWinPathKey(resolvedPaths[i].wstring())] = i;
        const std::filesystem::path parent = resolvedPaths[i].parent_path();
        const std::wstring dirKey = normalizeWinPathKey(parent.wstring());
        auto [it, inserted] = dirKeyToGroup.emplace(dirKey, groups.size());
        if (inserted) {
            groups.push_back({parent, {i}});
        } else {
            groups[it->second].indices.push_back(i);
        }
    }

    if (groups.empty() || isCancelled()) return;

    ComPtr<RecycleProgressSink> sink;
    sink.Attach(new RecycleProgressSink(filePaths, resolvedPaths, pathToIndex, reported, callbacks));

    {
        ScopedComSta com;
        if (!com.ok()) {
            for (size_t i = 0; i < total; i++) {
                if (!reported[i]) {
                    reported[i] = 1;
                    if (callbacks.onItemFinished) {
                        callbacks.onItemFinished(
                                i, filePaths[i], RecycleOutcome::Failed, "CoInitializeEx failed while recycling files");
                    }
                }
            }
            return;
        }

        ComPtr<IFileOperation> op;
        if (SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op))) && op) {
            op->SetOwnerWindow(win32_internal::hwndOf(ownerWindow));
            op->SetOperationFlags(
                    FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING |
                    FOF_SILENT | FOF_NOERRORUI | (hasDirectory ? 0 : FOF_NORECURSION));

            DWORD cookie = 0;
            const bool advised = SUCCEEDED(op->Advise(sink.Get(), &cookie));

            bool queuedAny = false;
            auto queueIndividualItems = [&](const std::vector<size_t>& indices) {
                for (const size_t idx : indices) {
                    if (isCancelled()) break;
                    ComPtr<IShellItem> item;
                    if (SUCCEEDED(SHCreateItemFromParsingName(
                                resolvedPaths[idx].c_str(), nullptr, IID_PPV_ARGS(&item))) &&
                        item) {
                        if (SUCCEEDED(op->DeleteItem(item.Get(), nullptr))) {
                            queuedAny = true;
                        }
                    }
                }
            };

            for (const DirGroup& group : groups) {
                if (isCancelled()) break;

                UniqueCoTaskMem<PIDLIST_ABSOLUTE> parentPidl;
                ComPtr<IShellFolder> parentFolder;
                bool boundParent = false;
                if (!group.dirPath.empty() &&
                    SUCCEEDED(SHParseDisplayName(group.dirPath.c_str(), nullptr, parentPidl.put(), 0, nullptr)) &&
                    parentPidl) {
                    if (SUCCEEDED(SHBindToObject(
                                nullptr, parentPidl.get(), nullptr, IID_PPV_ARGS(&parentFolder))) &&
                        parentFolder) {
                        boundParent = true;
                    }
                }

                if (boundParent) {
                    std::vector<UniqueCoTaskMem<PITEMID_CHILD>> ownedChildPidls;
                    ownedChildPidls.reserve(group.indices.size());
                    std::vector<PCUITEMID_CHILD> childPidls;
                    childPidls.reserve(group.indices.size());
                    std::vector<size_t> parsedIndices;
                    parsedIndices.reserve(group.indices.size());
                    std::vector<size_t> fallbackIndices;

                    for (const size_t idx : group.indices) {
                        if (isCancelled()) break;
                        std::wstring fname = resolvedPaths[idx].filename().wstring();
                        UniqueCoTaskMem<PITEMID_CHILD> childPidl;
                        if (!fname.empty() &&
                            SUCCEEDED(parentFolder->ParseDisplayName(
                                    nullptr, nullptr, fname.data(), nullptr, childPidl.put(), nullptr)) &&
                            childPidl) {
                            childPidls.push_back(childPidl.get());
                            ownedChildPidls.push_back(std::move(childPidl));
                            parsedIndices.push_back(idx);
                        } else {
                            fallbackIndices.push_back(idx);
                        }
                    }

                    if (!childPidls.empty() && !isCancelled()) {
                        ComPtr<IShellItemArray> itemArray;
                        if (SUCCEEDED(SHCreateShellItemArray(
                                    parentPidl.get(), parentFolder.Get(),
                                    static_cast<UINT>(childPidls.size()),
                                    childPidls.data(),
                                    &itemArray)) &&
                            itemArray) {
                            if (SUCCEEDED(op->DeleteItems(itemArray.Get()))) {
                                queuedAny = true;
                            }
                        } else {
                            fallbackIndices.insert(
                                    fallbackIndices.end(), parsedIndices.begin(), parsedIndices.end());
                        }
                    }

                    queueIndividualItems(fallbackIndices);
                } else {
                    queueIndividualItems(group.indices);
                }
            }

            // The sink is what blocks permanent deletes, so never run without it.
            if (advised && queuedAny && !isCancelled()) {
                op->PerformOperations();
            }

            if (advised) {
                op->Unadvise(cookie);
            }
        }
    }

    // If not canceled, report any remaining items that were not visited by PostDeleteItem.
    if (!isCancelled()) {
        for (size_t i = 0; i < total; i++) {
            if (!reported[i]) {
                reported[i] = 1;
                const RecycleOutcome outcome = sink->outcomeFor(resolvedPaths[i]);
                if (callbacks.onItemFinished) {
                    callbacks.onItemFinished(
                            i, filePaths[i], outcome, recycleErrorText(outcome, resolvedPaths[i]));
                }
            }
        }
    }
}

std::optional<std::array<uint8_t, 32>> computeFileSha256(
        const std::filesystem::path& filePath,
        const std::atomic<bool>* cancelFlag,
        std::atomic<int>* subProgress0To1000) {
    UniqueHandle hFile(CreateFileW(
            filePath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr));
    if (!hFile) return std::nullopt;

    LARGE_INTEGER fileSize{};
    GetFileSizeEx(hFile.get(), &fileSize);

    UniqueBCryptAlg alg;
    if (BCryptOpenAlgorithmProvider(&alg.handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return std::nullopt;
    }

    DWORD objLen = 0;
    DWORD cbData = 0;
    if (BCryptGetProperty(
                alg.handle, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen),
                sizeof(objLen), &cbData, 0) != 0 ||
        objLen == 0) {
        return std::nullopt;
    }

    std::vector<uint8_t> hashObj(objLen);
    UniqueBCryptHash hash;
    if (BCryptCreateHash(alg.handle, &hash.handle, hashObj.data(), objLen, nullptr, 0, 0) != 0) {
        return std::nullopt;
    }

    std::vector<uint8_t> buf(256u * 1024u);
    uint64_t totalRead = 0;
    for (;;) {
        if (cancelFlag != nullptr && cancelFlag->load(std::memory_order_relaxed)) {
            return std::nullopt;
        }
        DWORD bytesRead = 0;
        if (!ReadFile(hFile.get(), buf.data(), static_cast<DWORD>(buf.size()), &bytesRead, nullptr)) {
            return std::nullopt;
        }
        if (bytesRead == 0) break;
        if (BCryptHashData(hash.handle, buf.data(), bytesRead, 0) != 0) {
            return std::nullopt;
        }
        totalRead += bytesRead;
        if (subProgress0To1000 != nullptr && fileSize.QuadPart > 0) {
            const double frac = std::clamp(
                    static_cast<double>(totalRead) / static_cast<double>(fileSize.QuadPart),
                    0.0, 1.0);
            subProgress0To1000->store(static_cast<int>(std::lround(frac * 1000.0)), std::memory_order_relaxed);
        }
    }

    std::array<uint8_t, 32> out{};
    if (BCryptFinishHash(hash.handle, out.data(), static_cast<DWORD>(out.size()), 0) != 0) {
        return std::nullopt;
    }
    return out;
}

}  // namespace platform
