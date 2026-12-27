#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>

// Thumbnail pictures saved under ~/.epsydo/thumbs/.
//
// Each saved thumbnail gets the same "modified" time as its source file, and is only used while the two match.
// That way any other file that takes over the path, older or newer, gets its own thumbnail.
namespace thumb_disk_cache {

using SourceTime = std::optional<std::filesystem::file_time_type>;

// Read this before reading the source file, so a file that changes meanwhile is not mistaken for the old one.
SourceTime sourceTimeOf(const std::filesystem::path& sourcePath);

// ~/.epsydo/thumbs/<path>/<filename><suffix>. The suffix is .thumb512.png, .sine2sa4.png (audio) or
// .folder512v4.png (folders).
std::filesystem::path pathFor(const std::filesystem::path& sourcePath);

bool isFresh(const std::filesystem::path& thumbPath, const std::filesystem::path& sourcePath);

bool save(const std::filesystem::path& thumbPath, const SourceTime& sourceTime,
        const uint8_t* rgba, int width, int height);

}  // namespace thumb_disk_cache
