#pragma once

#include <filesystem>
#include <string>

// Reads file info and embedded image metadata (PNG tEXt/zTXt/iTXt/eXIf, JPEG EXIF/XMP/COM,
// GIF comments, BMP headers) and formats it as clean UTF-8 text for display/copying.
std::string formatImageMetadataReport(
        const std::filesystem::path& filePath, int knownWidth = 0, int knownHeight = 0);
