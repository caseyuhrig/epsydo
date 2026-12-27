#pragma once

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
};

std::string utf8FromPath(const std::filesystem::path& p);
std::string asciiLower(std::string_view s);
std::string lowerExtensionUtf8(const std::filesystem::path& p);

const std::vector<std::string_view>& supportedImageExtensions();
bool isImagePath(const std::filesystem::path& p);
bool isVideoPath(const std::filesystem::path& p);
bool isAudioPath(const std::filesystem::path& p);
bool isPdfPath(const std::filesystem::path& p);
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

}  // namespace file_utils
