#include "thumb_disk_cache.h"

#include "file_utils.h"
#include "image_io.h"
#include "platform.h"

#include <string>
#include <system_error>
#include <utility>

namespace thumb_disk_cache {
namespace {

// The "created" date of every stamped thumbnail: January 1, 2000. No older thumbnail has it.
constexpr uint64_t STAMPED = 125911584000000000;

bool stamp(const std::filesystem::path& thumbPath, const std::filesystem::file_time_type sourceTime) {
    std::error_code ec;
    std::filesystem::last_write_time(thumbPath, sourceTime, ec);
    return !ec && platform::setCreationTime(thumbPath, STAMPED);
}

std::string sanitizeComponentUtf8(std::string text) {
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

}  // namespace

SourceTime sourceTimeOf(const std::filesystem::path& sourcePath) {
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(sourcePath, ec);
    return ec ? std::nullopt : SourceTime(time);
}

std::filesystem::path pathFor(const std::filesystem::path& sourcePath) {
    std::error_code dirEc;
    const bool isDir = std::filesystem::is_directory(sourcePath, dirEc) && !dirEc;

    // Avoid expensive Windows weakly_canonical() kernel calls when sourcePath is already absolute.
    const std::filesystem::path full = sourcePath.is_absolute()
            ? sourcePath.lexically_normal()
            : file_utils::resolveFullPath(sourcePath);
    std::filesystem::path out = platform::epsydoHomeDir() / "thumbs";

    const std::filesystem::path parent = full.parent_path();
    for (const std::filesystem::path& part : parent) {
        std::string utf8 = file_utils::utf8FromPath(part);
        if (utf8.empty() || utf8 == "/" || utf8 == "\\" || utf8 == ".") continue;
        const std::string clean = sanitizeComponentUtf8(std::move(utf8));
        if (!clean.empty()) out /= pathFromUtf8(clean);
    }

    std::string filename = sanitizeComponentUtf8(file_utils::utf8FromPath(full.filename()));
    if (filename.empty()) filename = isDir ? "folder" : "image";
    const char* suffix = ".thumb512.png";
    if (isDir) {
        suffix = ".folder512v4.png";
    } else if (file_utils::isAudioPath(sourcePath)) {
        suffix = ".sine2sa4.png";
    }
    out /= pathFromUtf8(filename + suffix);
    return out;
}

bool isFresh(const std::filesystem::path& thumbPath, const std::filesystem::path& sourcePath) {
    const SourceTime thumbTime = sourceTimeOf(thumbPath);
    const SourceTime sourceTime = sourceTimeOf(sourcePath);
    if (!thumbTime.has_value() || !sourceTime.has_value()) return false;
    if (platform::queryFileTimes(thumbPath).creationTicks == STAMPED) return *thumbTime == *sourceTime;
    if (*thumbTime < *sourceTime) return false;
    stamp(thumbPath, *sourceTime);
    return true;
}

bool save(const std::filesystem::path& thumbPath, const SourceTime& sourceTime,
        const uint8_t* rgba, const int width, const int height) {
    return sourceTime.has_value() && writePngFileAtomic(thumbPath, rgba, width, height) && stamp(thumbPath, *sourceTime);
}

}  // namespace thumb_disk_cache
