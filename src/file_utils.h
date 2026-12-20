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

std::filesystem::path makeUniqueTempPath(const std::filesystem::path& targetPath);
bool writeFileAtomic(const std::filesystem::path& targetPath, std::string_view bytes);

}  // namespace file_utils
