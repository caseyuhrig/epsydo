#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace file_utils {

enum class MediaKind {
    Unknown,
    Image,
    Video,
    Audio,
    Pdf,
    Archive,
    Text,
};

std::filesystem::path pathFromUtf8(std::string_view utf8);
std::string utf8FromPath(const std::filesystem::path& p);
std::filesystem::path stripTrailingSeparators(const std::filesystem::path& input);
std::string formatBytes(uint64_t bytes);
std::string asciiLower(std::string_view s);
std::string lowerExtensionUtf8(const std::filesystem::path& p);

// Platform-aware path key helpers (case-insensitive & backslash-normalized on Windows, exact on POSIX).
char preferredPathSeparator();
std::string normalizeFilenameKey(std::string_view nameUtf8);
std::string normalizePathKey(const std::filesystem::path& p);
bool pathsEqual(const std::filesystem::path& a, const std::filesystem::path& b);
std::string cleanFolderPathString(std::string raw);
std::string normalizeFolderKeyString(std::string_view raw);

const std::vector<std::string_view>& supportedImageExtensions();
bool isImagePath(const std::filesystem::path& p);
bool isVideoPath(const std::filesystem::path& p);
bool isAudioPath(const std::filesystem::path& p);
bool isPdfPath(const std::filesystem::path& p);
bool isArchivePath(const std::filesystem::path& p);
bool isTextPath(const std::filesystem::path& p);
MediaKind classifyPath(const std::filesystem::path& p);

// Absolute, normalized path. Follows symlinks and junctions all the way to the real file or folder.
std::filesystem::path resolveFullPath(const std::filesystem::path& p);

// Same as resolveFullPath, but if p itself is a symlink or junction, the result still names the link.
// Use this for anything that deletes or renames p, so it acts on the link and not on what it points to.
std::filesystem::path resolveFullPathKeepLink(const std::filesystem::path& p);

// True if p itself is a symlink or junction.
bool isLinkPath(const std::filesystem::path& p);

// True unless p is definitely gone. Does not follow links, so a broken link still counts as present.
bool pathEntryExists(const std::filesystem::path& p);

enum class ReadFileStatus {
    Ok,
    Missing,  // The file does not exist.
    Failed,   // The file is there (or may be), but it could not be read. Never treat this as empty.
};

// Reads a whole UTF-8 text file and strips a leading BOM. Retries briefly if another program has it locked.
ReadFileStatus readTextFile(const std::filesystem::path& p, std::string& out);

std::filesystem::path makeUniqueTempPath(const std::filesystem::path& targetPath);
bool writeFileAtomic(const std::filesystem::path& targetPath, std::string_view bytes);

// Lightweight content-version stamp (last write time + byte size) used to detect in-place
// external overwrites without re-hashing files.
struct FileStamp {
    bool valid = false;
    int64_t mtimeTicks = 0;
    uint64_t size = 0;

    bool operator==(const FileStamp& o) const {
        return valid && o.valid && mtimeTicks == o.mtimeTicks && size == o.size;
    }
    bool operator!=(const FileStamp& o) const { return !(*this == o); }
};

inline FileStamp readFileStamp(const std::filesystem::path& p) {
    FileStamp s;
    std::error_code ec1;
    std::error_code ec2;
    const auto mt = std::filesystem::last_write_time(p, ec1);
    const auto sz = std::filesystem::file_size(p, ec2);
    if (!ec1 && !ec2) {
        s.valid = true;
        s.mtimeTicks = static_cast<int64_t>(mt.time_since_epoch().count());
        s.size = static_cast<uint64_t>(sz);
    }
    return s;
}

}  // namespace file_utils
