#include "thumb_cache.h"

#include "folder_index.h"
#include "image_io.h"
#include "platform.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

bool isSupportedVideoExtension(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return ext == ".mp4" || ext == ".m4v" || ext == ".mov" || ext == ".mkv" ||
           ext == ".webm" || ext == ".avi" || ext == ".wmv" || ext == ".flv" ||
           ext == ".mpg" || ext == ".mpeg" || ext == ".ts" || ext == ".m2ts" ||
           ext == ".mts" || ext == ".3gp" || ext == ".ogv" || ext == ".vob" ||
           ext == ".asf" || ext == ".rmvb" || ext == ".divx";
}

bool isOpaqueFullFrameThumbnail(const uint8_t* rgba, const int w, const int h) {
    if (rgba == nullptr || w < 8 || h < 8) return false;
    auto alphaAt = [&](const int x, const int y) -> uint8_t {
        return rgba[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u + 3u];
    };
    // Floating OS file/folder icons have transparent corners/margins, whereas real image/video
    // thumbnails fill their rectangular bitmap edge-to-edge with opaque pixels.
    const int inset = std::min(2, std::min(w, h) / 4);
    if (alphaAt(inset, inset) < 240 ||
        alphaAt(w - 1 - inset, inset) < 240 ||
        alphaAt(inset, h - 1 - inset) < 240 ||
        alphaAt(w - 1 - inset, h - 1 - inset) < 240) {
        return false;
    }
    size_t borderSamples = 0;
    size_t opaqueSamples = 0;
    const int stepX = std::max(1, w / 32);
    const int stepY = std::max(1, h / 32);
    for (int x = 0; x < w; x += stepX) {
        borderSamples += 2;
        if (alphaAt(x, 0) >= 240) opaqueSamples++;
        if (alphaAt(x, h - 1) >= 240) opaqueSamples++;
    }
    for (int y = 0; y < h; y += stepY) {
        borderSamples += 2;
        if (alphaAt(0, y) >= 240) opaqueSamples++;
        if (alphaAt(w - 1, y) >= 240) opaqueSamples++;
    }
    return borderSamples > 0 && (opaqueSamples * 100u >= borderSamples * 90u);
}

bool computeBottomStripIsLight(
        const uint8_t* rgba, const int w, const int h,
        const uint8_t bgR, const uint8_t bgG, const uint8_t bgB) {
    if (rgba == nullptr || w <= 0 || h <= 0) return false;
    const int yStart = std::max(0, h - std::max(1, (h * 24) / 100));
    double lumSum = 0.0;
    size_t count = 0;
    for (int y = yStart; y < h; y++) {
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
        for (int x = 0; x < w; x++) {
            const size_t o = rowOff + static_cast<size_t>(x) * 4u;
            const double a = static_cast<double>(rgba[o + 3]) / 255.0;
            const double r = (rgba[o + 0] * a + bgR * (1.0 - a)) / 255.0;
            const double g = (rgba[o + 1] * a + bgG * (1.0 - a)) / 255.0;
            const double b = (rgba[o + 2] * a + bgB * (1.0 - a)) / 255.0;
            lumSum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
            count++;
        }
    }
    return count > 0 && (lumSum / static_cast<double>(count)) > 0.50;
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
            rgba[idx + 0] = static_cast<uint8_t>(std::clamp(std::lround(r), 0l, 255l));
            rgba[idx + 1] = static_cast<uint8_t>(std::clamp(std::lround(g), 0l, 255l));
            rgba[idx + 2] = static_cast<uint8_t>(std::clamp(std::lround(b), 0l, 255l));
            rgba[idx + 3] = 255;
        }
    }

    std::string label = utf8FromPath(folderPath.filename());
    if (label.empty()) label = utf8FromPath(folderPath);
    platform::drawCenteredTextOnRgba(
            rgba.data(), dim, dim,
            static_cast<int>(std::lround(14.0f * scale)),
            static_cast<int>(std::lround(172.0f * scale)),
            static_cast<int>(std::lround(242.0f * scale)),
            static_cast<int>(std::lround(244.0f * scale)),
            label, static_cast<int>(std::lround(22.0f * scale)), true,
            238, 241, 246, true);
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
    stoppingAtomic_.store(false, std::memory_order_release);
    const unsigned int hw = std::thread::hardware_concurrency();
    // Cap at 4 low-priority workers so thumbnail generation stays fast without starving the UI thread or disk I/O.
    const unsigned int threadCount = std::clamp(hw > 3 ? hw / 2 : 2u, 2u, 4u);
    workers_.reserve(threadCount);
    for (unsigned int i = 0; i < threadCount; i++) {
        workers_.emplace_back([this]() { workerLoop(); });
    }
}

void ThumbCache::requestStop() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) return;
        stopping_ = true;
        stoppingAtomic_.store(true, std::memory_order_release);
        workToken_.fetch_add(1, std::memory_order_acq_rel);
        pending_.clear();
        completed_.clear();
        completedIndices_.clear();
        inFlight_.clear();
    }
    cv_.notify_all();
}

void ThumbCache::stop() {
    requestStop();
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
    stoppingAtomic_.store(false, std::memory_order_release);
}

void ThumbCache::setFolder(const uint64_t folderGeneration, std::vector<std::filesystem::path> files) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        folderGeneration_ = folderGeneration;
        activeGen_.store(folderGeneration, std::memory_order_release);
        workToken_.fetch_add(1, std::memory_order_acq_rel);
        files_ = std::move(files);
        pending_.clear();
        inFlight_.clear();
        completedIndices_.clear();
        completed_.clear();
    }
    cv_.notify_all();
}

void ThumbCache::clearPending() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        workToken_.fetch_add(1, std::memory_order_acq_rel);
        pending_.clear();
        inFlight_.clear();
        completedIndices_.clear();
        completed_.clear();
    }
    cv_.notify_all();
}

void ThumbCache::setBackdropRgb(const uint8_t r, const uint8_t g, const uint8_t b) {
    const uint32_t packed = (static_cast<uint32_t>(r) << 16) |
                            (static_cast<uint32_t>(g) << 8) |
                            static_cast<uint32_t>(b);
    backdropRgb_.store(packed, std::memory_order_relaxed);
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
    std::filesystem::path out = platform::epsydoHomeDir() / "thumbs";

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

bool ThumbCache::isCancelled(const uint64_t folderGeneration, const uint64_t workToken) const {
    return stoppingAtomic_.load(std::memory_order_acquire) ||
           activeGen_.load(std::memory_order_acquire) != folderGeneration ||
           workToken_.load(std::memory_order_acquire) != workToken;
}

CompletedThumb ThumbCache::loadOrGenerate(
        const uint64_t folderGeneration, const uint64_t workToken,
        const size_t fileIndex, const std::filesystem::path& sourcePath) const {
    CompletedThumb result;
    result.folderGeneration = folderGeneration;
    result.fileIndex = fileIndex;

    try {
    if (isCancelled(folderGeneration, workToken)) {
        return result;
    }

    const uint32_t bgPacked = backdropRgb_.load(std::memory_order_relaxed);
    const uint8_t bgR = static_cast<uint8_t>((bgPacked >> 16) & 0xFFu);
    const uint8_t bgG = static_cast<uint8_t>((bgPacked >> 8) & 0xFFu);
    const uint8_t bgB = static_cast<uint8_t>(bgPacked & 0xFFu);

    auto finalizeContrast = [&]() {
        if (!result.rgba.empty() && result.width > 0 && result.height > 0) {
            result.bottomIsLight = computeBottomStripIsLight(
                    result.rgba.data(), result.width, result.height, bgR, bgG, bgB);
        }
    };

    auto applyShellBitmap = [&](platform::RgbaBitmap& shellBmp, const bool isDir) -> bool {
        if (shellBmp.width <= 0 || shellBmp.height <= 0 || shellBmp.rgba.empty()) return false;
        int dstW = shellBmp.width;
        int dstH = shellBmp.height;
        if (dstW > MAX_THUMB_DIM || dstH > MAX_THUMB_DIM) {
            const double scale = std::min(
                    static_cast<double>(MAX_THUMB_DIM) / static_cast<double>(dstW),
                    static_cast<double>(MAX_THUMB_DIM) / static_cast<double>(dstH));
            dstW = std::clamp(static_cast<int>(std::lround(dstW * scale)), 1, MAX_THUMB_DIM);
            dstH = std::clamp(static_cast<int>(std::lround(dstH * scale)), 1, MAX_THUMB_DIM);
            result.rgba = resizeRgbaSrgb(shellBmp.rgba.data(), shellBmp.width, shellBmp.height, dstW, dstH);
        } else {
            result.rgba = std::move(shellBmp.rgba);
        }
        if (result.rgba.empty()) return false;
        result.width = dstW;
        result.height = dstH;
        result.isFullFrameThumb = !isDir && shellBmp.isThumbnail &&
                isOpaqueFullFrameThumbnail(result.rgba.data(), dstW, dstH);
        finalizeContrast();
        return true;
    };

    // Directories & non-image files: extract crisp native OS Shell icons / previews,
    // with cached ffmpeg video frame generation whenever Windows only returns a generic icon.
    std::error_code dirEc;
    const bool isDir = std::filesystem::is_directory(sourcePath, dirEc) && !dirEc;
    const bool isVideo = !isDir && isSupportedVideoExtension(sourcePath);
    if (isDir || !FolderIndex::isSupportedImageExtension(sourcePath)) {
        if (isVideo) {
            const std::filesystem::path videoThumbPath = cachePathFor(sourcePath);
            if (isThumbCacheFresh(videoThumbPath, sourcePath)) {
                LoadedImage cached = decodeImageFile(videoThumbPath);
                if (cached.pixels != nullptr &&
                    cached.width > 0 && cached.height > 0 &&
                    cached.width <= MAX_THUMB_DIM && cached.height <= MAX_THUMB_DIM) {
                    result.width = cached.width;
                    result.height = cached.height;
                    const size_t bytes = static_cast<size_t>(cached.width) * static_cast<size_t>(cached.height) * 4u;
                    result.rgba.resize(bytes);
                    std::memcpy(result.rgba.data(), cached.pixels, bytes);
                    result.isFullFrameThumb = true;
                    finalizeContrast();
                    return result;
                }
            }
            if (isCancelled(folderGeneration, workToken)) return result;

            platform::RgbaBitmap shellBmp = platform::extractFileThumbnailRgba(
                    sourcePath, MAX_THUMB_DIM, /*preferThumbnailOnly=*/true);
            if (shellBmp.isThumbnail && applyShellBitmap(shellBmp, false)) {
                return result;
            }
            if (!isCancelled(folderGeneration, workToken) &&
                platform::extractVideoThumbnailPng(sourcePath, videoThumbPath, MAX_THUMB_DIM)) {
                LoadedImage gen = decodeImageFile(videoThumbPath);
                if (gen.pixels != nullptr &&
                    gen.width > 0 && gen.height > 0 &&
                    gen.width <= MAX_THUMB_DIM && gen.height <= MAX_THUMB_DIM) {
                    result.width = gen.width;
                    result.height = gen.height;
                    const size_t bytes = static_cast<size_t>(gen.width) * static_cast<size_t>(gen.height) * 4u;
                    result.rgba.resize(bytes);
                    std::memcpy(result.rgba.data(), gen.pixels, bytes);
                    result.isFullFrameThumb = true;
                    finalizeContrast();
                    return result;
                }
            }
            if (applyShellBitmap(shellBmp, false)) {
                return result;
            }
            result.failed = true;
            return result;
        }

        platform::RgbaBitmap shellBmp = platform::extractFileThumbnailRgba(
                sourcePath, MAX_THUMB_DIM, /*preferThumbnailOnly=*/!isDir);
        if (applyShellBitmap(shellBmp, isDir)) {
            return result;
        }
        if (isDir) {
            result.width = MAX_THUMB_DIM;
            result.height = MAX_THUMB_DIM;
            result.rgba = renderFolderTileRgba(sourcePath, MAX_THUMB_DIM);
            result.isFullFrameThumb = false;
            finalizeContrast();
            return result;
        }
        result.failed = true;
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
            result.isFullFrameThumb = true;
            finalizeContrast();
            return result;
        }
    }

    if (isCancelled(folderGeneration, workToken)) {
        return result;
    }

    // Slow path: decode source image, SIMD-resize to <= MAX_THUMB_DIM, and persist to disk cache.
    LoadedImage source = decodeImageFile(sourcePath);
    if (source.pixels == nullptr || source.width <= 0 || source.height <= 0) {
        result.failed = true;
        return result;
    }

    if (isCancelled(folderGeneration, workToken)) {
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
    result.isFullFrameThumb = true;
    finalizeContrast();
    if (!isCancelled(folderGeneration, workToken)) {
        writePngFileAtomic(thumbPath, result.rgba.data(), dstW, dstH);
    }
    return result;
    } catch (...) {
        result.rgba.clear();
        result.width = 0;
        result.height = 0;
        result.failed = true;
        return result;
    }
}

void ThumbCache::workerLoop() {
    platform::setCurrentThreadLowPriority();
    for (;;) {
        uint64_t jobGen = 0;
        uint64_t jobToken = 0;
        size_t jobIndex = 0;
        std::filesystem::path jobPath;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return stopping_ || !pending_.empty(); });
            if (stopping_) return;

            jobGen = folderGeneration_;
            jobToken = workToken_.load(std::memory_order_acquire);
            jobIndex = pending_.front();
            pending_.pop_front();
            if (jobIndex >= files_.size()) continue;
            if (!inFlight_.emplace(jobIndex, jobToken).second) continue;
            jobPath = files_[jobIndex];
        }

        CompletedThumb done;
        try {
            done = loadOrGenerate(jobGen, jobToken, jobIndex, jobPath);
        } catch (...) {
            done = {};
            done.folderGeneration = jobGen;
            done.fileIndex = jobIndex;
            done.failed = true;
        }

        {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (const auto it = inFlight_.find(jobIndex); it != inFlight_.end() && it->second == jobToken) {
                inFlight_.erase(it);
            }
            if (!stopping_ &&
                jobGen == folderGeneration_ &&
                jobToken == workToken_.load(std::memory_order_acquire) &&
                (done.failed || !done.rgba.empty())) {
                completedIndices_.insert(jobIndex);
                completed_.push_back(std::move(done));
            }
        }
    }
}
