#include "thumb_cache.h"

#include "image_io.h"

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
