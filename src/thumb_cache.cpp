#include "thumb_cache.h"

#include "image_io.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

std::filesystem::path homeDirectory() {
#ifdef _WIN32
    if (const wchar_t* profile = _wgetenv(L"USERPROFILE"); profile != nullptr && *profile != L'\0') {
        return std::filesystem::path(profile);
    }
    const wchar_t* drive = _wgetenv(L"HOMEDRIVE");
    const wchar_t* path = _wgetenv(L"HOMEPATH");
    if (drive != nullptr && path != nullptr) {
        return std::filesystem::path(std::wstring(drive) + std::wstring(path));
    }
    return std::filesystem::temp_directory_path();
#else
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != '\0') {
        return std::filesystem::path(home);
    }
    return std::filesystem::temp_directory_path();
#endif
}

std::string sanitizeComponentUtf8(std::string text) {
    // Strip leading UNC slashes and trailing Windows drive colon (e.g. "C:" -> "C", "\\wsl.localhost" -> "wsl.localhost").
    while (!text.empty() && (text.front() == '\\' || text.front() == '/')) {
        text.erase(text.begin());
    }
    if (text.size() == 2 && text[1] == ':') {
        text.pop_back();
    }
    for (char& ch : text) {
        if (ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') {
            ch = '_';
        }
    }
    return text;
}

bool isThumbCacheFresh(const std::filesystem::path& thumbPath, const std::filesystem::path& sourcePath) {
    std::error_code ec1;
    std::error_code ec2;
    if (!std::filesystem::is_regular_file(thumbPath, ec1) || ec1) return false;
    const auto thumbTime = std::filesystem::last_write_time(thumbPath, ec1);
    const auto srcTime = std::filesystem::last_write_time(sourcePath, ec2);
    if (ec1 || ec2) return false;
    return thumbTime >= srcTime;
}

float sdRoundBox(const float px, const float py, const float cx, const float cy,
                 const float hx, const float hy, const float r) {
    const float qx = std::abs(px - cx) - (hx - r);
    const float qy = std::abs(py - cy) - (hy - r);
    const float ox = std::max(qx, 0.0f);
    const float oy = std::max(qy, 0.0f);
    return std::hypot(ox, oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

float smoothstepf(const float edge0, const float edge1, const float x) {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

std::vector<uint8_t> renderFolderTileRgba(const std::filesystem::path& folderPath, const int dim) {
    std::vector<uint8_t> rgba(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 255);
#ifdef _WIN32
    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    if (screenDc != nullptr) ReleaseDC(nullptr, screenDc);
    if (memDc == nullptr) return rgba;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dim;
    bmi.bmiHeader.biHeight = -dim;  // Top-down 32-bit BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (bmp == nullptr || dibBits == nullptr) {
        if (bmp != nullptr) DeleteObject(bmp);
        DeleteDC(memDc);
        return rgba;
    }

    HGDIOBJ oldBmp = SelectObject(memDc, bmp);
    auto* bgra = static_cast<uint8_t*>(dibBits);

    // Draw dark slate background + antialiased SDF folder outline icon into the DIB.
    const float scale = static_cast<float>(dim) / 256.0f;
    constexpr float bgR = 22.0f, bgG = 24.0f, bgB = 29.0f;
    constexpr float strokeR = 232.0f, strokeG = 192.0f, strokeB = 102.0f;
    constexpr float strokeW = 4.0f;

    for (int y = 0; y < dim; y++) {
        const float py = (static_cast<float>(y) + 0.5f) / scale;
        for (int x = 0; x < dim; x++) {
            const float px = (static_cast<float>(x) + 0.5f) / scale;
            const float dBody = sdRoundBox(px, py, 128.0f, 110.0f, 76.0f, 50.0f, 10.0f);
            const float dTab = sdRoundBox(px, py, 83.0f, 61.0f, 31.0f, 17.0f, 7.0f);
            const float d = std::min(dBody, dTab);

            const float outerMask = 1.0f - smoothstepf(-0.75f, 0.75f, d);
            const float innerMask = 1.0f - smoothstepf(-strokeW - 0.75f, -strokeW + 0.75f, d);
            const float borderMask = std::clamp(outerMask - innerMask, 0.0f, 1.0f);

            const float tintAlpha = innerMask * 0.11f;
            float r = bgR * (1.0f - tintAlpha) + strokeR * tintAlpha;
            float g = bgG * (1.0f - tintAlpha) + strokeG * tintAlpha;
            float b = bgB * (1.0f - tintAlpha) + strokeB * tintAlpha;

            r = r * (1.0f - borderMask) + strokeR * borderMask;
            g = g * (1.0f - borderMask) + strokeG * borderMask;
            b = b * (1.0f - borderMask) + strokeB * borderMask;

            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(dim) + static_cast<size_t>(x)) * 4u;
            bgra[idx + 0] = static_cast<uint8_t>(std::clamp(std::lround(b), 0l, 255l));
            bgra[idx + 1] = static_cast<uint8_t>(std::clamp(std::lround(g), 0l, 255l));
            bgra[idx + 2] = static_cast<uint8_t>(std::clamp(std::lround(r), 0l, 255l));
            bgra[idx + 3] = 255;
        }
    }

    // Draw folder name centered cleanly underneath the folder outline.
    std::wstring label = folderPath.filename().wstring();
    if (label.empty()) label = folderPath.wstring();

    SetBkMode(memDc, TRANSPARENT);
    SetTextColor(memDc, RGB(238, 241, 246));
    HFONT font = CreateFontW(
            -static_cast<int>(std::lround(22.0f * scale)), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HGDIOBJ oldFont = font != nullptr ? SelectObject(memDc, font) : nullptr;

    RECT textRect{
            static_cast<int>(std::lround(14.0f * scale)),
            static_cast<int>(std::lround(172.0f * scale)),
            static_cast<int>(std::lround(242.0f * scale)),
            static_cast<int>(std::lround(244.0f * scale))};
    DrawTextW(memDc, label.c_str(), -1, &textRect,
            DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL | DT_END_ELLIPSIS | DT_NOPREFIX);

    if (oldFont != nullptr) SelectObject(memDc, oldFont);
    if (font != nullptr) DeleteObject(font);
    SelectObject(memDc, oldBmp);

    const size_t pixels = static_cast<size_t>(dim) * static_cast<size_t>(dim);
    for (size_t i = 0; i < pixels; i++) {
        rgba[i * 4 + 0] = bgra[i * 4 + 2];
        rgba[i * 4 + 1] = bgra[i * 4 + 1];
        rgba[i * 4 + 2] = bgra[i * 4 + 0];
        rgba[i * 4 + 3] = 255;
    }

    DeleteObject(bmp);
    DeleteDC(memDc);
#else
    (void)folderPath;
#endif
    return rgba;
}

}  // namespace

ThumbCache::~ThumbCache() {
    stop();
}

void ThumbCache::start() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (running_) return;
    running_ = true;
    stopping_ = false;
    const unsigned int hw = std::thread::hardware_concurrency();
    const unsigned int threadCount = std::clamp(hw > 2 ? hw - 1 : 2u, 2u, 8u);
    workers_.reserve(threadCount);
    for (unsigned int i = 0; i < threadCount; i++) {
        workers_.emplace_back([this]() { workerLoop(); });
    }
}

void ThumbCache::stop() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) return;
        stopping_ = true;
        pending_.clear();
    }
    cv_.notify_all();
    for (std::thread& worker : workers_) {
        if (worker.joinable()) worker.join();
    }
    workers_.clear();
    const std::lock_guard<std::mutex> lock(mutex_);
    completed_.clear();
    completedIndices_.clear();
    inFlight_.clear();
    files_.clear();
    running_ = false;
    stopping_ = false;
}

void ThumbCache::setFolder(const uint64_t folderGeneration, std::vector<std::filesystem::path> files) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        folderGeneration_ = folderGeneration;
        files_ = std::move(files);
        pending_.clear();
        inFlight_.clear();
        completedIndices_.clear();
        completed_.clear();
    }
    cv_.notify_all();
}

void ThumbCache::setPriorityQueue(const uint64_t folderGeneration, const std::vector<size_t>& indices) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (folderGeneration != folderGeneration_) return;
        pending_.clear();
        for (const size_t idx : indices) {
            if (idx < files_.size() &&
                inFlight_.find(idx) == inFlight_.end() &&
                completedIndices_.find(idx) == completedIndices_.end()) {
                pending_.push_back(idx);
            }
        }
    }
    cv_.notify_all();
}

size_t ThumbCache::pollCompleted(std::vector<CompletedThumb>& out, const size_t maxCount) {
    const std::lock_guard<std::mutex> lock(mutex_);
    size_t count = 0;
    while (count < maxCount && !completed_.empty()) {
        completedIndices_.erase(completed_.front().fileIndex);
        out.push_back(std::move(completed_.front()));
        completed_.pop_front();
        count++;
    }
    return count;
}

bool ThumbCache::hasPendingWork() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !pending_.empty() || !inFlight_.empty() || !completed_.empty();
}

std::filesystem::path ThumbCache::cachePathFor(const std::filesystem::path& sourcePath) {
    const std::filesystem::path full = resolveFullPath(sourcePath);
    std::filesystem::path out = homeDirectory() / ".epsydo" / "thumbs";

    const std::filesystem::path parent = full.parent_path();
    for (const std::filesystem::path& part : parent) {
        std::string utf8 = utf8FromPath(part);
        if (utf8.empty() || utf8 == "/" || utf8 == "\\" || utf8 == ".") continue;
        std::string clean = sanitizeComponentUtf8(std::move(utf8));
        if (!clean.empty()) {
            out /= pathFromUtf8(clean);
        }
    }

    std::string filename = sanitizeComponentUtf8(utf8FromPath(full.filename()));
    if (filename.empty()) filename = "image";
    out /= pathFromUtf8(filename + ".thumb.png");
    return out;
}

CompletedThumb ThumbCache::loadOrGenerate(
        const uint64_t folderGeneration, const size_t fileIndex, const std::filesystem::path& sourcePath) {
    CompletedThumb result;
    result.folderGeneration = folderGeneration;
    result.fileIndex = fileIndex;

    // Folder tiles are synthesized directly in memory (no disk cache entry needed).
    std::error_code dirEc;
    if (std::filesystem::is_directory(sourcePath, dirEc) && !dirEc) {
        result.width = MAX_THUMB_DIM;
        result.height = MAX_THUMB_DIM;
        result.rgba = renderFolderTileRgba(sourcePath, MAX_THUMB_DIM);
        return result;
    }

    const std::filesystem::path thumbPath = cachePathFor(sourcePath);

    // Fast path: load already-generated cached thumbnail if newer than the source image.
    if (isThumbCacheFresh(thumbPath, sourcePath)) {
        LoadedImage cached = decodeImageFile(thumbPath);
        if (cached.pixels != nullptr &&
            cached.width > 0 && cached.height > 0 &&
            cached.width <= MAX_THUMB_DIM && cached.height <= MAX_THUMB_DIM) {
            result.width = cached.width;
            result.height = cached.height;
            const size_t bytes = static_cast<size_t>(cached.width) * static_cast<size_t>(cached.height) * 4u;
            result.rgba.resize(bytes);
            std::memcpy(result.rgba.data(), cached.pixels, bytes);
            return result;
        }
    }

    // Slow path: decode source image, SIMD-resize to <= MAX_THUMB_DIM, and persist to disk cache.
    LoadedImage source = decodeImageFile(sourcePath);
    if (source.pixels == nullptr || source.width <= 0 || source.height <= 0) {
        result.failed = true;
        return result;
    }

    int dstW = source.width;
    int dstH = source.height;
    if (source.width > MAX_THUMB_DIM || source.height > MAX_THUMB_DIM) {
        const double scale = std::min(
                static_cast<double>(MAX_THUMB_DIM) / static_cast<double>(source.width),
                static_cast<double>(MAX_THUMB_DIM) / static_cast<double>(source.height));
        dstW = std::clamp(static_cast<int>(std::lround(source.width * scale)), 1, MAX_THUMB_DIM);
        dstH = std::clamp(static_cast<int>(std::lround(source.height * scale)), 1, MAX_THUMB_DIM);
        result.rgba = resizeRgbaSrgb(source.pixels, source.width, source.height, dstW, dstH);
    } else {
        const size_t bytes = static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u;
        result.rgba.resize(bytes);
        std::memcpy(result.rgba.data(), source.pixels, bytes);
    }

    if (result.rgba.empty()) {
        result.failed = true;
        return result;
    }

    result.width = dstW;
    result.height = dstH;
    writePngFileAtomic(thumbPath, result.rgba.data(), dstW, dstH);
    return result;
}

void ThumbCache::workerLoop() {
    for (;;) {
        uint64_t jobGen = 0;
        size_t jobIndex = 0;
        std::filesystem::path jobPath;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return stopping_ || !pending_.empty(); });
            if (stopping_) return;

            jobGen = folderGeneration_;
            jobIndex = pending_.front();
            pending_.pop_front();
            if (jobIndex >= files_.size()) continue;
            if (!inFlight_.insert(jobIndex).second) continue;
            jobPath = files_[jobIndex];
        }

        CompletedThumb done = loadOrGenerate(jobGen, jobIndex, jobPath);

        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (jobGen == folderGeneration_) {
                inFlight_.erase(jobIndex);
                if (!stopping_) {
                    completedIndices_.insert(jobIndex);
                    completed_.push_back(std::move(done));
                }
            }
        }
    }
}
