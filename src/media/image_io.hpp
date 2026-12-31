#pragma once

#include "core/file_utils.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

struct AnimationFrame {
    std::vector<uint8_t> rgba;
    int delayMs = 100;
};

struct LoadedAnimation {
    int width = 0;
    int height = 0;
    std::vector<AnimationFrame> frames;

    bool isAnimated() const { return frames.size() > 1; }
};

struct LoadedImage {
    enum class PixelAllocator {
        Stbi,
        WebP,
        Malloc,
    };

    unsigned char* pixels = nullptr;
    PixelAllocator allocator = PixelAllocator::Stbi;
    int width = 0;
    int height = 0;
    std::optional<LoadedAnimation> animation;
    std::string error;

    LoadedImage() = default;
    ~LoadedImage() { release(); }

    LoadedImage(const LoadedImage&) = delete;
    LoadedImage& operator=(const LoadedImage&) = delete;

    LoadedImage(LoadedImage&& other) noexcept
        : pixels(other.pixels),
          allocator(other.allocator),
          width(other.width),
          height(other.height),
          animation(std::move(other.animation)),
          error(std::move(other.error)) {
        other.pixels = nullptr;
        other.allocator = PixelAllocator::Stbi;
        other.width = 0;
        other.height = 0;
    }

    LoadedImage& operator=(LoadedImage&& other) noexcept {
        if (this != &other) {
            release();
            pixels = other.pixels;
            allocator = other.allocator;
            width = other.width;
            height = other.height;
            animation = std::move(other.animation);
            error = std::move(other.error);
            other.pixels = nullptr;
            other.allocator = PixelAllocator::Stbi;
            other.width = 0;
            other.height = 0;
        }
        return *this;
    }

    void release();
};

// Path conversion helpers (all but pathFromUtf8 forward to file_utils).
std::filesystem::path pathFromUtf8(const std::string& utf8);
std::string utf8FromPath(const std::filesystem::path& path);
std::filesystem::path resolveFullPath(const std::filesystem::path& filePath);
std::filesystem::path resolveFullPathKeepLink(const std::filesystem::path& filePath);

// Decodes any supported image file (stb_image formats + WebP, with EXIF auto-orientation)
// into tightly packed 4-channel RGBA8 pixels. When decodeAnimation is true, also decodes
// all frames of animated GIF/WebP files into result.animation.
LoadedImage decodeImageFile(const std::filesystem::path& filePath, bool decodeAnimation = false);

// Decodes an encoded image (PNG/JPEG/WebP/etc.) already in memory into tightly packed RGBA8 pixels.
LoadedImage decodeImageMemory(const uint8_t* data, size_t size);

// Resizes RGBA8 sRGB pixels using SIMD-accelerated stb_image_resize2 into a new tightly packed RGBA8 vector.
std::vector<uint8_t> resizeRgbaSrgb(
        const unsigned char* srcPixels, int srcWidth, int srcHeight, int dstWidth, int dstHeight);

// Writes RGBA8 pixels to a PNG file atomically (via temporary file + rename).
// When sourceStamp is provided and valid, embeds an `epsydo_stamp` PNG tEXt chunk right after
// IHDR so cache freshness checks can verify exact source mtime + byte size without full decode.
bool writePngFileAtomic(
        const std::filesystem::path& targetPath,
        const uint8_t* rgba,
        int width,
        int height,
        const std::optional<file_utils::FileStamp>& sourceStamp = std::nullopt);

// Reads the embedded `epsydo_stamp` PNG tEXt chunk from the header of a cached thumbnail PNG.
file_utils::FileStamp readPngFileStamp(const std::filesystem::path& pngPath);

// Shared video & audio extension classifiers (forwarding to file_utils).
bool isSupportedVideoExtension(const std::filesystem::path& filePath);
bool isSupportedAudioExtension(const std::filesystem::path& filePath);

// Dual 128-bit perceptual difference hash (horizontal + vertical dHash) for visual similarity / near-duplicates.
struct PerceptualHash {
    uint64_t hBits = 0;
    uint64_t vBits = 0;
    bool valid = false;
};

PerceptualHash computePerceptualDHash(const uint8_t* rgba, int width, int height);
int perceptualHashDistance(const PerceptualHash& a, const PerceptualHash& b);

// Returns a 9-bit dominant color mask for an RGBA image:
//   bit 0=Red, 1=Orange, 2=Yellow, 3=Green, 4=Cyan, 5=Blue, 6=Purple, 7=Dark, 8=Light.
uint16_t computeDominantColorMask(const uint8_t* rgba, int width, int height);

// Reads image dimensions and channel count from headers without full pixel decode.
bool probeImageDimensions(const std::filesystem::path& filePath, int& width, int& height, int& channels);

// Inflates a zlib-compressed stream (e.g., PNG zTXt / compressed iTXt chunks) using stb_image.
std::optional<std::string> inflateZlibBytes(const uint8_t* data, size_t size);
