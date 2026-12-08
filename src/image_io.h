#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

struct LoadedImage {
    unsigned char* pixels = nullptr;
    int width = 0;
    int height = 0;
    std::string error;

    LoadedImage() = default;
    ~LoadedImage() { release(); }

    LoadedImage(const LoadedImage&) = delete;
    LoadedImage& operator=(const LoadedImage&) = delete;

    LoadedImage(LoadedImage&& other) noexcept
        : pixels(other.pixels), width(other.width), height(other.height), error(std::move(other.error)) {
        other.pixels = nullptr;
        other.width = 0;
        other.height = 0;
    }

    LoadedImage& operator=(LoadedImage&& other) noexcept {
        if (this != &other) {
            release();
            pixels = other.pixels;
            width = other.width;
            height = other.height;
            error = std::move(other.error);
            other.pixels = nullptr;
            other.width = 0;
            other.height = 0;
        }
        return *this;
    }

    void release();
};

std::filesystem::path pathFromUtf8(const std::string& utf8);
std::string utf8FromPath(const std::filesystem::path& path);
std::filesystem::path resolveFullPath(const std::filesystem::path& filePath);

// Decodes any stb_image-supported file into tightly packed 4-channel RGBA8 pixels.
LoadedImage decodeImageFile(const std::filesystem::path& filePath);

// Resizes RGBA8 sRGB pixels using SIMD-accelerated stb_image_resize2 into a new tightly packed RGBA8 vector.
std::vector<uint8_t> resizeRgbaSrgb(
        const unsigned char* srcPixels, int srcWidth, int srcHeight, int dstWidth, int dstHeight);

// Writes RGBA8 pixels to a PNG file atomically (via temporary file + rename).
bool writePngFileAtomic(const std::filesystem::path& targetPath, const uint8_t* rgba, int width, int height);

// Reads image dimensions and channel count from headers without full pixel decode.
bool probeImageDimensions(const std::filesystem::path& filePath, int& width, int& height, int& channels);

// Inflates a zlib-compressed stream (e.g., PNG zTXt / compressed iTXt chunks) using stb_image.
std::optional<std::string> inflateZlibBytes(const uint8_t* data, size_t size);
