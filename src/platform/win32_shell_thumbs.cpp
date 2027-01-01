#include "platform/platform.hpp"
#include "platform/win32_internal.hpp"
#include "platform/win32_raii.hpp"

#include <windows.h>
#include <commctrl.h>
#include <commoncontrols.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cwchar>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000
#endif

namespace platform {

namespace win32_internal {

RgbaBitmap hbitmapToRgba(HBITMAP hbm) {
    RgbaBitmap out;
    if (hbm == nullptr) return out;
    BITMAP bm{};
    if (GetObjectW(hbm, sizeof(bm), &bm) == 0 ||
        bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > 8192 || bm.bmHeight > 8192) {
        return out;
    }

    const int w = bm.bmWidth;
    const int h = bm.bmHeight;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    std::vector<uint8_t> bgra(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
    int lines = 0;
    {
        UniqueWindowDc hdc = UniqueWindowDc::screen();
        if (!hdc) return out;
        lines = GetDIBits(hdc.get(), hbm, 0, static_cast<UINT>(h), bgra.data(), &bi, DIB_RGB_COLORS);
    }
    if (lines == 0) return out;

    bool anyAlpha = false;
    for (size_t i = 3; i < bgra.size(); i += 4) {
        if (bgra[i] != 0) {
            anyAlpha = true;
            break;
        }
    }

    out.width = w;
    out.height = h;
    out.rgba.resize(bgra.size());
    int minX = w, minY = h, maxX = -1, maxY = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            uint8_t b = bgra[i + 0];
            uint8_t g = bgra[i + 1];
            uint8_t r = bgra[i + 2];
            uint8_t a = anyAlpha ? bgra[i + 3] : 255;
            // Shell bitmaps are premultiplied BGRA; unpremultiply to straight RGBA for consistent blending.
            if (anyAlpha && a > 0 && a < 255) {
                r = static_cast<uint8_t>(std::min(255u, (static_cast<unsigned>(r) * 255u + a / 2u) / a));
                g = static_cast<uint8_t>(std::min(255u, (static_cast<unsigned>(g) * 255u + a / 2u) / a));
                b = static_cast<uint8_t>(std::min(255u, (static_cast<unsigned>(b) * 255u + a / 2u) / a));
            }
            out.rgba[i + 0] = r;
            out.rgba[i + 1] = g;
            out.rgba[i + 2] = b;
            out.rgba[i + 3] = a;
            if (anyAlpha && a > 8) {
                if (x < minX) minX = x;
                if (y < minY) minY = y;
                if (x > maxX) maxX = x;
                if (y > maxY) maxY = y;
            }
        }
    }

    // Some Windows Shell thumbnailers (e.g. non-empty folders with only empty subfolders, or legacy icon
    // handlers) embed a small centered/corner icon inside a huge 512x512 transparent canvas. Trim excess
    // transparent padding so the icon scales consistently with regular full-size Shell icons.
    if (anyAlpha && maxX >= minX && maxY >= minY) {
        const int cw = maxX - minX + 1;
        const int ch = maxY - minY + 1;
        if (cw < (w * 3) / 4 && ch < (h * 3) / 4 && cw >= 16 && ch >= 16) {
            const int contentSide = std::max(cw, ch);
            const int pad = std::max(2, contentSide / 16);
            const int side = std::min(std::max(w, h), contentSide + pad * 2);
            const int cx = (minX + maxX + 1) / 2;
            const int cy = (minY + maxY + 1) / 2;
            const int x0 = cx - side / 2;
            const int y0 = cy - side / 2;
            std::vector<uint8_t> cropped(static_cast<size_t>(side) * static_cast<size_t>(side) * 4u, 0);
            for (int y = 0; y < side; y++) {
                const int sy = y0 + y;
                if (sy < 0 || sy >= h) continue;
                const int dstStartX = std::max(0, -x0);
                const int dstEndX = std::min(side, w - x0);
                if (dstEndX <= dstStartX) continue;
                const int srcStartX = x0 + dstStartX;
                std::memcpy(
                        cropped.data() + (static_cast<size_t>(y) * static_cast<size_t>(side) + static_cast<size_t>(dstStartX)) * 4u,
                        out.rgba.data() + (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(srcStartX)) * 4u,
                        static_cast<size_t>(dstEndX - dstStartX) * 4u);
            }
            out.width = side;
            out.height = side;
            out.rgba = std::move(cropped);
        }
    }
    return out;
}

RgbaBitmap hiconToRgba(HICON hIcon) {
    RgbaBitmap out;
    if (hIcon == nullptr) return out;
    ICONINFO ii{};
    if (!GetIconInfo(hIcon, &ii)) return out;

    UniqueBitmap colorBmp(ii.hbmColor);
    UniqueBitmap maskBmp(ii.hbmMask);
    if (!colorBmp) return out;

    BITMAP bm{};
    if (GetObjectW(colorBmp.get(), sizeof(bm), &bm) == 0 ||
        bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > 4096 || bm.bmHeight > 4096) {
        return out;
    }

    const int w = bm.bmWidth;
    const int h = bm.bmHeight;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    std::vector<uint8_t> colorBgra(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u, 0);
    std::vector<uint8_t> maskBgra;
    bool hasAlpha = false;
    int lines = 0;
    {
        UniqueWindowDc hdc = UniqueWindowDc::screen();
        if (!hdc) return out;
        lines = GetDIBits(hdc.get(), colorBmp.get(), 0, static_cast<UINT>(h), colorBgra.data(), &bi, DIB_RGB_COLORS);
        if (lines > 0) {
            for (size_t i = 3; i < colorBgra.size(); i += 4) {
                if (colorBgra[i] != 0) {
                    hasAlpha = true;
                    break;
                }
            }
            if (!hasAlpha && maskBmp) {
                maskBgra.resize(colorBgra.size(), 0);
                if (GetDIBits(hdc.get(), maskBmp.get(), 0, static_cast<UINT>(h), maskBgra.data(), &bi, DIB_RGB_COLORS) == 0) {
                    maskBgra.clear();
                }
            }
        }
    }
    if (lines == 0) return out;

    out.width = w;
    out.height = h;
    out.rgba.resize(colorBgra.size());
    int minX = w, minY = h, maxX = -1, maxY = -1;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            const uint8_t b = colorBgra[i + 0];
            const uint8_t g = colorBgra[i + 1];
            const uint8_t r = colorBgra[i + 2];
            uint8_t a = 255;
            if (hasAlpha) {
                a = colorBgra[i + 3];
            } else if (!maskBgra.empty()) {
                a = (maskBgra[i + 0] == 0 && maskBgra[i + 1] == 0 && maskBgra[i + 2] == 0) ? 255 : 0;
            }
            out.rgba[i + 0] = r;
            out.rgba[i + 1] = g;
            out.rgba[i + 2] = b;
            out.rgba[i + 3] = a;
            if (a > 8) {
                if (x < minX) minX = x;
                if (y < minY) minY = y;
                if (x > maxX) maxX = x;
                if (y > maxY) maxY = y;
            }
        }
    }

    // SHIL_JUMBO (256x256) puts legacy 48x48 icons in the top-left corner surrounded by empty transparency.
    // Crop tightly to the visible icon box when it occupies less than half of each axis so it renders centered.
    if (maxX >= minX && maxY >= minY) {
        const int cw = maxX - minX + 1;
        const int ch = maxY - minY + 1;
        if (cw < w / 2 && ch < h / 2 && cw >= 16 && ch >= 16) {
            const int side = std::max(cw, ch);
            const int x0 = std::clamp(minX - (side - cw) / 2, 0, w - side);
            const int y0 = std::clamp(minY - (side - ch) / 2, 0, h - side);
            std::vector<uint8_t> cropped(static_cast<size_t>(side) * static_cast<size_t>(side) * 4u, 0);
            for (int y = 0; y < side; y++) {
                std::memcpy(
                        cropped.data() + static_cast<size_t>(y) * static_cast<size_t>(side) * 4u,
                        out.rgba.data() + (static_cast<size_t>(y0 + y) * static_cast<size_t>(w) + static_cast<size_t>(x0)) * 4u,
                        static_cast<size_t>(side) * 4u);
            }
            out.width = side;
            out.height = side;
            out.rgba = std::move(cropped);
        }
    }
    return out;
}

}  // namespace win32_internal

namespace {

// Leaf SEH-protected helper (no C++ destructors in frame) so buggy/corrupt third-party
// Windows Shell thumbnail extensions (SVG/AI/EPS/PDF/video codecs) can never crash the process.
bool extractShellHbitmapSeh(
        const wchar_t* fullPath,
        const int maxDim,
        const ShellThumbMode mode,
        HBITMAP* outHbm,
        bool* outIsThumbnail) {
    if (fullPath == nullptr || outHbm == nullptr || outIsThumbnail == nullptr) return false;
    *outHbm = nullptr;
    *outIsThumbnail = false;
    __try {
        const DWORD attrs = GetFileAttributesW(fullPath);
        const bool isCloudPlaceholder =
                (attrs != INVALID_FILE_ATTRIBUTES) &&
                ((attrs & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0);

        IShellItemImageFactory* factory = nullptr;
        if (FAILED(SHCreateItemFromParsingName(fullPath, nullptr, IID_PPV_ARGS(&factory))) || factory == nullptr) {
            return false;
        }
        SIZE sz{maxDim, maxDim};
        HBITMAP hbm = nullptr;
        HRESULT hr = E_FAIL;
        bool isThumb = false;
        const int cacheFlag = (isCloudPlaceholder || mode == ShellThumbMode::CacheOnly)
                ? SIIGBF_INCACHEONLY
                : 0;

        if (mode == ShellThumbMode::CacheOnly) {
            hr = factory->GetImage(
                    sz, SIIGBF_THUMBNAILONLY | SIIGBF_INCACHEONLY | SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &hbm);
            isThumb = SUCCEEDED(hr) && hbm != nullptr;
        } else if (mode == ShellThumbMode::IconOnly) {
            hr = factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
            isThumb = false;
        } else if (mode == ShellThumbMode::PreferThumbnail) {
            hr = factory->GetImage(
                    sz, SIIGBF_THUMBNAILONLY | SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK | cacheFlag, &hbm);
            if (SUCCEEDED(hr) && hbm != nullptr) {
                isThumb = true;
            } else {
                hbm = nullptr;
                hr = factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
                isThumb = false;
            }
        } else {
            hr = factory->GetImage(
                    sz, SIIGBF_THUMBNAILONLY | SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK | cacheFlag, &hbm);
            if (SUCCEEDED(hr) && hbm != nullptr) {
                isThumb = true;
            } else {
                hbm = nullptr;
                hr = factory->GetImage(
                        sz, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK | cacheFlag, &hbm);
                if (FAILED(hr) || hbm == nullptr) {
                    hbm = nullptr;
                    hr = factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
                }
                isThumb = false;
            }
        }
        factory->Release();
        if (SUCCEEDED(hr) && hbm != nullptr) {
            *outHbm = hbm;
            *outIsThumbnail = isThumb;
            return true;
        }
        return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Persistent COM STA worker for Shell thumbnail extraction with hung-extension detection & recovery.
// Many Shell extensions (D2D/SVG/EPS/AI/PDF/video codecs) crash with heap corruption in ntdll.dll
// when called concurrently from multiple threads, so requests normally run one at a time on a single
// STA thread. If a Shell extension hangs past timeoutMs, the hung STA thread is retired and a fresh
// replacement STA thread is spawned immediately so queued items (videos, other files) keep moving.
class ShellThumbStaWorker {
public:
    static constexpr int kMaxHungWorkers = 6;

    static ShellThumbStaWorker& instance() {
        // Intentionally leaked on process exit so shutdown never deadlocks waiting on COM/loader lock.
        static auto* inst = new ShellThumbStaWorker();
        return *inst;
    }

    ShellThumbResult extract(
            const std::wstring& fullPath,
            const int maxDim,
            const ShellThumbMode mode,
            const int timeoutMs,
            const std::function<bool()>& isCancelled) {
        ShellThumbResult out;
        auto req = std::make_shared<Request>();
        req->fullPath = fullPath;
        req->maxDim = maxDim;
        req->mode = mode;
        req->isCancelled = isCancelled;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (activeWorker_ == nullptr || activeWorker_->retired.load(std::memory_order_acquire)) {
                if (hungWorkerCount_.load(std::memory_order_acquire) >= kMaxHungWorkers) {
                    out.timedOut = true;
                    return out;
                }
                spawnWorkerLocked();
            }
            queue_.push_back(req);
        }
        cv_.notify_one();

        const int clampedTimeoutMs = std::clamp(timeoutMs, 200, 30000);
        const auto queueWaitLimit = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(std::max(clampedTimeoutMs * 3, 6000));

        std::unique_lock<std::mutex> rlock(req->mutex);
        // Phase 1: wait for the STA thread to dequeue and start this request.
        while (!req->started && !req->done) {
            if (isCancelled && isCancelled()) {
                req->abandoned = true;
                return out;
            }
            if (std::chrono::steady_clock::now() >= queueWaitLimit) {
                req->abandoned = true;
                out.timedOut = true;
                return out;
            }
            req->cv.wait_for(rlock, std::chrono::milliseconds(50));
        }

        // Phase 2: execution has started on the STA thread; enforce timeoutMs on the Shell call itself.
        const auto execDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(clampedTimeoutMs);
        while (!req->done) {
            if (isCancelled && isCancelled()) {
                // Caller no longer needs the result; don't retire a healthy worker unless it actually hangs.
                req->abandoned = true;
                return out;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= execDeadline) {
                req->abandoned = true;
                rlock.unlock();
                retireIfStillRunning(req);
                out.timedOut = true;
                return out;
            }
            const auto remaining = execDeadline - now;
            const auto step = std::min(
                    remaining,
                    std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(50)));
            req->cv.wait_for(rlock, step);
        }

        out.bitmap = std::move(req->result);
        return out;
    }

private:
    struct Request {
        std::wstring fullPath;
        int maxDim = 0;
        ShellThumbMode mode = ShellThumbMode::Default;
        std::function<bool()> isCancelled;
        std::mutex mutex;
        std::condition_variable cv;
        bool started = false;
        bool done = false;
        bool abandoned = false;
        RgbaBitmap result;
    };

    struct StaWorkerState {
        std::atomic<bool> retired{false};
        std::shared_ptr<Request> currentReq;  // guarded by ShellThumbStaWorker::mutex_
    };

    ShellThumbStaWorker() {
        const std::lock_guard<std::mutex> lock(mutex_);
        spawnWorkerLocked();
    }

    void spawnWorkerLocked() {
        auto state = std::make_shared<StaWorkerState>();
        activeWorker_ = state;
        std::thread([this, state]() { runLoop(state); }).detach();
    }

    void retireIfStillRunning(const std::shared_ptr<Request>& hungReq) {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (activeWorker_ != nullptr &&
                !activeWorker_->retired.load(std::memory_order_acquire) &&
                activeWorker_->currentReq == hungReq) {
                activeWorker_->retired.store(true, std::memory_order_release);
                const int hungCount = hungWorkerCount_.fetch_add(1, std::memory_order_acq_rel) + 1;
                if (hungCount < kMaxHungWorkers) {
                    spawnWorkerLocked();
                } else {
                    activeWorker_.reset();
                }
            }
        }
        cv_.notify_all();
    }

    void runLoop(std::shared_ptr<StaWorkerState> state) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        struct RetiredWorkerGuard {
            ShellThumbStaWorker* self;
            std::shared_ptr<StaWorkerState> workerState;
            ~RetiredWorkerGuard() {
                if (workerState && workerState->retired.load(std::memory_order_acquire)) {
                    self->hungWorkerCount_.fetch_sub(1, std::memory_order_acq_rel);
                    const std::lock_guard<std::mutex> lock(self->mutex_);
                    if (self->hungWorkerCount_.load(std::memory_order_acquire) < kMaxHungWorkers &&
                        (self->activeWorker_ == nullptr ||
                         self->activeWorker_->retired.load(std::memory_order_acquire)) &&
                        !self->queue_.empty()) {
                        self->spawnWorkerLocked();
                        self->cv_.notify_one();
                    }
                }
            }
        } retiredGuard{this, state};

        win32_internal::ScopedComSta com;
        for (;;) {
            std::shared_ptr<Request> req;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [&]() {
                    return state->retired.load(std::memory_order_acquire) || !queue_.empty();
                });
                if (state->retired.load(std::memory_order_acquire)) {
                    state->currentReq.reset();
                    break;
                }
                req = std::move(queue_.front());
                queue_.pop_front();
                state->currentReq = req;
            }

            bool skip = false;
            {
                const std::lock_guard<std::mutex> rlock(req->mutex);
                if (req->abandoned || (req->isCancelled && req->isCancelled())) {
                    req->done = true;
                    skip = true;
                } else {
                    req->started = true;
                }
            }
            req->cv.notify_one();

            if (!skip) {
                RgbaBitmap bmp;
                try {
                    HBITMAP rawHbm = nullptr;
                    bool isThumb = false;
                    if (extractShellHbitmapSeh(
                            req->fullPath.c_str(), req->maxDim, req->mode, &rawHbm, &isThumb) &&
                        rawHbm != nullptr) {
                        win32_internal::UniqueBitmap hbm(rawHbm);
                        bmp = win32_internal::hbitmapToRgba(hbm.get());
                        bmp.isThumbnail = isThumb && !bmp.rgba.empty();
                    }
                } catch (...) {
                    bmp = {};
                }

                {
                    const std::lock_guard<std::mutex> rlock(req->mutex);
                    if (!req->abandoned) {
                        req->result = std::move(bmp);
                    }
                    req->done = true;
                }
                req->cv.notify_one();
            }

            bool retired = false;
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                state->currentReq.reset();
                retired = state->retired.load(std::memory_order_acquire);
            }
            if (retired) {
                break;
            }
        }
    }

    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::shared_ptr<Request>> queue_;
    std::shared_ptr<StaWorkerState> activeWorker_;
    std::atomic<int> hungWorkerCount_{0};
};

}  // namespace

ShellThumbResult extractFileThumbnailRgbaEx(
        const std::filesystem::path& filePath,
        const int maxDim,
        const ShellThumbMode mode,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    try {
        if (filePath.empty() || maxDim <= 0) return {};
        const std::filesystem::path full = win32_internal::fastFullPath(filePath);
        if (full.empty()) return {};
        return ShellThumbStaWorker::instance().extract(full.wstring(), maxDim, mode, timeoutMs, isCancelled);
    } catch (...) {
        return {};
    }
}

static RgbaBitmap extractFileTypeIconRgba(
        const std::filesystem::path& filePath, const bool isDirectory, const int maxDim) {
    try {
        if (maxDim <= 0) return {};
        win32_internal::ScopedComSta com;
        std::wstring queryName = isDirectory ? L"folder" : filePath.extension().wstring();
        if (queryName.empty()) queryName = L"file";

        SHFILEINFOW sfi{};
        const DWORD attrs = isDirectory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        if (SHGetFileInfoW(
                queryName.c_str(),
                attrs,
                &sfi,
                sizeof(sfi),
                SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX) == 0) {
            return {};
        }

        win32_internal::UniqueIcon hIcon;
        const int listOrder[2] = {
            (maxDim >= 64) ? SHIL_JUMBO : ((maxDim <= 32) ? SHIL_LARGE : SHIL_EXTRALARGE),
            (maxDim >= 64) ? SHIL_EXTRALARGE : SHIL_EXTRALARGE,
        };
        for (const int listId : listOrder) {
            Microsoft::WRL::ComPtr<IImageList> iml;
            if (SUCCEEDED(SHGetImageList(listId, IID_PPV_ARGS(&iml))) && iml) {
                if (SUCCEEDED(iml->GetIcon(sfi.iIcon, ILD_TRANSPARENT, hIcon.put())) && hIcon) {
                    break;
                }
            }
        }
        if (!hIcon) {
            SHFILEINFOW iconInfo{};
            if (SHGetFileInfoW(
                    queryName.c_str(),
                    attrs,
                    &iconInfo,
                    sizeof(iconInfo),
                    SHGFI_USEFILEATTRIBUTES | SHGFI_ICON | SHGFI_LARGEICON) != 0) {
                hIcon.reset(iconInfo.hIcon);
            }
        }
        if (!hIcon) return {};

        RgbaBitmap bmp = win32_internal::hiconToRgba(hIcon.get());
        bmp.isThumbnail = false;
        return bmp;
    } catch (...) {
        return {};
    }
}

namespace {

bool queryRealAndCustomSysIconIndex(
        const std::filesystem::path& filePath,
        const bool isDirectory,
        std::filesystem::path& outFullPath,
        int& outRealIconIndex,
        bool& outIsCustom) {
    outFullPath.clear();
    outRealIconIndex = -1;
    outIsCustom = false;
    if (filePath.empty()) return false;

    outFullPath = win32_internal::fastFullPath(filePath);
    if (outFullPath.empty()) return false;

    SHFILEINFOW realInfo{};
    if (SHGetFileInfoW(outFullPath.c_str(), 0, &realInfo, sizeof(realInfo), SHGFI_SYSICONINDEX) == 0) {
        return false;
    }
    outRealIconIndex = realInfo.iIcon;

    std::wstring genericName = isDirectory ? L"folder" : outFullPath.extension().wstring();
    if (genericName.empty()) genericName = L"file";
    const DWORD genericAttrs = isDirectory ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    SHFILEINFOW genericInfo{};
    if (SHGetFileInfoW(
                genericName.c_str(),
                genericAttrs,
                &genericInfo,
                sizeof(genericInfo),
                SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX) != 0) {
        outIsCustom = (realInfo.iIcon != genericInfo.iIcon);
    }
    return true;
}

}  // namespace

PathIconResult extractPathIconRgba(
        const std::filesystem::path& filePath, const bool isDirectory, const int maxDim) {
    PathIconResult result;
    try {
        if (filePath.empty() || maxDim <= 0) return result;
        win32_internal::ScopedComSta com;

        std::filesystem::path full;
        int realIconIdx = -1;
        const bool hasReal = queryRealAndCustomSysIconIndex(
                filePath, isDirectory, full, realIconIdx, result.isCustom);

        if (hasReal && !full.empty()) {
            // Prefer IShellItemImageFactory for crisp arbitrary-size custom/special icons (e.g. desktop.ini, Downloads).
            // Omit SIIGBF_BIGGERSIZEOK for small UI icons (<=24px) so Windows returns the small tab/sidebar glyph variant.
            Microsoft::WRL::ComPtr<IShellItemImageFactory> factory;
            if (SUCCEEDED(SHCreateItemFromParsingName(full.c_str(), nullptr, IID_PPV_ARGS(&factory))) && factory) {
                const int reqPx = std::clamp(maxDim, 16, 512);
                SIZE sz{reqPx, reqPx};
                const SIIGBF flags = (reqPx <= 24)
                        ? SIIGBF_ICONONLY
                        : (SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK);
                win32_internal::UniqueBitmap hbm;
                if (SUCCEEDED(factory->GetImage(sz, flags, hbm.put())) && hbm) {
                    result.bitmap = win32_internal::hbitmapToRgba(hbm.get());
                    result.bitmap.isThumbnail = false;
                    if (!result.bitmap.rgba.empty()) {
                        return result;
                    }
                }
            }

            // Fallback: extract real path icon directly from the Windows system image list.
            win32_internal::UniqueIcon hIcon;
            const int listOrder[2] = {
                (maxDim >= 64) ? SHIL_JUMBO : SHIL_EXTRALARGE,
                (maxDim >= 64) ? SHIL_EXTRALARGE : SHIL_LARGE,
            };
            for (const int listId : listOrder) {
                Microsoft::WRL::ComPtr<IImageList> iml;
                if (SUCCEEDED(SHGetImageList(listId, IID_PPV_ARGS(&iml))) && iml) {
                    if (SUCCEEDED(iml->GetIcon(realIconIdx, ILD_TRANSPARENT, hIcon.put())) && hIcon) {
                        break;
                    }
                }
            }
            if (!hIcon) {
                SHFILEINFOW iconInfo{};
                if (SHGetFileInfoW(full.c_str(), 0, &iconInfo, sizeof(iconInfo),
                        SHGFI_ICON | SHGFI_LARGEICON) != 0) {
                    hIcon.reset(iconInfo.hIcon);
                }
            }
            if (hIcon) {
                result.bitmap = win32_internal::hiconToRgba(hIcon.get());
                result.bitmap.isThumbnail = false;
                if (!result.bitmap.rgba.empty()) {
                    return result;
                }
            }
        }

        // Final fallback: generic file-type or folder icon by extension/attributes.
        result.isCustom = false;
        result.bitmap = extractFileTypeIconRgba(filePath, isDirectory, maxDim);
        return result;
    } catch (...) {
        return {};
    }
}

RgbaBitmap extractGenericFolderIconRgba(const int maxDim) {
    return extractFileTypeIconRgba(std::filesystem::path("folder"), /*isDirectory=*/true, maxDim);
}

namespace {

bool queryFolderIconResourceLocation(
        const std::filesystem::path& fullPath,
        const bool isCustom,
        std::wstring& outDllPath,
        int& outIndex) {
    outDllPath.clear();
    outIndex = 0;

    if (isCustom && !fullPath.empty()) {
        Microsoft::WRL::ComPtr<IShellItem> item;
        if (SUCCEEDED(SHCreateItemFromParsingName(fullPath.c_str(), nullptr, IID_PPV_ARGS(&item))) && item) {
            Microsoft::WRL::ComPtr<IExtractIconW> extractor;
            if (SUCCEEDED(item->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(&extractor))) && extractor) {
                wchar_t iconFile[MAX_PATH]{};
                int idx = 0;
                UINT flags = 0;
                if (SUCCEEDED(extractor->GetIconLocation(GIL_FORSHELL, iconFile, MAX_PATH, &idx, &flags)) &&
                    (flags & GIL_NOTFILENAME) == 0 && iconFile[0] != L'\0') {
                    outDllPath = iconFile;
                    outIndex = idx;
                    return true;
                }
            }
        }
    }

    SHSTOCKICONINFO sii{};
    sii.cbSize = sizeof(sii);
    if (SUCCEEDED(SHGetStockIconInfo(SIID_FOLDER, SHGSI_ICONLOCATION, &sii)) && sii.szPath[0] != L'\0') {
        outDllPath = sii.szPath;
        outIndex = sii.iIcon;
        return true;
    }
    return false;
}

}  // namespace

namespace win32_internal {

AppIcons loadPathWindowIcons(const std::filesystem::path& path, const bool isDirectory) {
    AppIcons icons;
    try {
        if (!isDirectory && path.empty()) return icons;
        ScopedComSta com;

        std::filesystem::path full;
        int realIconIdx = -1;
        bool isCustom = false;
        const bool hasReal = !path.empty() &&
                queryRealAndCustomSysIconIndex(path, isDirectory, full, realIconIdx, isCustom);

        if (!isDirectory) {
            // For non-directory windows (e.g. image viewer), keep the app icon unless the file has a custom icon.
            if (!hasReal || !isCustom) return icons;
        }

        // Request HiDPI-ready icon sizes (at least 48px big / 24px small so Windows 11's 125%-150% DPI
        // taskbar renders the folder icon at full native 24 DIP size instead of a shrunken 16px bitmap).
        const int bigPx = std::max(48, GetSystemMetrics(SM_CXICON));
        const int smallPx = std::max(24, GetSystemMetrics(SM_CXSMICON));

        if (isDirectory) {
            std::wstring resDll;
            int resIdx = 0;
            if (queryFolderIconResourceLocation(hasReal ? full : std::filesystem::path{}, isCustom, resDll, resIdx)) {
                HICON hBig = nullptr;
                HICON hSmall = nullptr;
                if (SHDefExtractIconW(resDll.c_str(), resIdx, 0, &hBig, &hSmall,
                        MAKELONG(static_cast<WORD>(bigPx), static_cast<WORD>(smallPx))) == S_OK) {
                    if (hBig != nullptr) icons.big.reset(hBig);
                    if (hSmall != nullptr) icons.smallIcon.reset(hSmall);
                }
            }
            if (!icons.big) {
                SHSTOCKICONINFO sii{};
                sii.cbSize = sizeof(sii);
                if (!isCustom && SUCCEEDED(SHGetStockIconInfo(SIID_FOLDER, SHGSI_ICON | SHGSI_LARGEICON, &sii)) &&
                    sii.hIcon != nullptr) {
                    icons.big.reset(sii.hIcon);
                }
            }
            if (!icons.smallIcon) {
                SHSTOCKICONINFO sii{};
                sii.cbSize = sizeof(sii);
                if (!isCustom && SUCCEEDED(SHGetStockIconInfo(SIID_FOLDER, SHGSI_ICON | SHGSI_SMALLICON, &sii)) &&
                    sii.hIcon != nullptr) {
                    icons.smallIcon.reset(sii.hIcon);
                }
            }
            if (!hasReal && (!icons.big || !icons.smallIcon)) {
                SHFILEINFOW genericInfo{};
                if (SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &genericInfo, sizeof(genericInfo),
                        SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX) != 0) {
                    realIconIdx = genericInfo.iIcon;
                }
            }
        }

        // Fallback to Windows system image list if SHDefExtractIconW didn't populate both sizes.
        if (!icons.big && realIconIdx >= 0) {
            const int bigOrder[2] = {SHIL_EXTRALARGE, SHIL_LARGE};
            for (const int listId : bigOrder) {
                Microsoft::WRL::ComPtr<IImageList> iml;
                if (SUCCEEDED(SHGetImageList(listId, IID_PPV_ARGS(&iml))) && iml) {
                    if (SUCCEEDED(iml->GetIcon(realIconIdx, ILD_TRANSPARENT, icons.big.put())) && icons.big) {
                        break;
                    }
                }
            }
        }
        if (!icons.big) {
            SHFILEINFOW sfi{};
            const wchar_t* qPath = hasReal ? full.c_str() : L"folder";
            const DWORD attrs = hasReal ? 0u : FILE_ATTRIBUTE_DIRECTORY;
            const UINT flags = (hasReal ? 0u : SHGFI_USEFILEATTRIBUTES) | SHGFI_ICON | SHGFI_LARGEICON;
            if (SHGetFileInfoW(qPath, attrs, &sfi, sizeof(sfi), flags) != 0) {
                icons.big.reset(sfi.hIcon);
            }
        }

        if (!icons.smallIcon && realIconIdx >= 0) {
            const int smallList = (smallPx >= 24) ? SHIL_LARGE : SHIL_SMALL;
            Microsoft::WRL::ComPtr<IImageList> imlSmall;
            if (SUCCEEDED(SHGetImageList(smallList, IID_PPV_ARGS(&imlSmall))) && imlSmall) {
                (void)imlSmall->GetIcon(realIconIdx, ILD_TRANSPARENT, icons.smallIcon.put());
            }
        }
        if (!icons.smallIcon) {
            SHFILEINFOW smallInfo{};
            const wchar_t* qPath = hasReal ? full.c_str() : L"folder";
            const DWORD attrs = hasReal ? 0u : FILE_ATTRIBUTE_DIRECTORY;
            const UINT flags = (hasReal ? 0u : SHGFI_USEFILEATTRIBUTES) | SHGFI_ICON | SHGFI_SMALLICON;
            if (SHGetFileInfoW(qPath, attrs, &smallInfo, sizeof(smallInfo), flags) != 0) {
                icons.smallIcon.reset(smallInfo.hIcon);
            }
        }
        if (!icons.smallIcon && icons.big) {
            icons.smallIcon.reset(CopyIcon(icons.big.get()));
        }
        return icons;
    } catch (...) {
        return {};
    }
}

}  // namespace win32_internal

}  // namespace platform
