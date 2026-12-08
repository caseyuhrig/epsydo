#include "image_io.h"

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include <stb_image_resize2.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string_view>

namespace {

FILE* openFilePortable(const std::filesystem::path& filePath, const char* mode) {
#ifdef _WIN32
    wchar_t wideMode[8] = {};
    for (size_t i = 0; i < 7 && mode[i] != '\0'; i++) {
        wideMode[i] = static_cast<wchar_t>(mode[i]);
    }
    return _wfopen(filePath.c_str(), wideMode);
#else
    return std::fopen(filePath.c_str(), mode);
#endif
}

void writeChunkToFile(void* context, void* data, const int size) {
    auto* file = static_cast<FILE*>(context);
    if (file != nullptr && data != nullptr && size > 0) {
        std::fwrite(data, 1, static_cast<size_t>(size), file);
    }
}

std::atomic<uint64_t> tempFileCounter{0};

}  // namespace

void LoadedImage::release() {
    if (pixels != nullptr) {
        stbi_image_free(pixels);
        pixels = nullptr;
    }
}

std::filesystem::path pathFromUtf8(const std::string& utf8) {
    return std::filesystem::path(
            std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string utf8FromPath(const std::filesystem::path& path) {
    const std::u8string u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::filesystem::path resolveFullPath(const std::filesystem::path& filePath) {
    std::error_code ec;
    std::filesystem::path full = std::filesystem::weakly_canonical(filePath, ec);
    if (!ec && !full.empty()) return full;
    ec.clear();
    full = std::filesystem::absolute(filePath, ec);
    if (!ec && !full.empty()) return full.lexically_normal();
    return filePath.lexically_normal();
}

LoadedImage decodeImageFile(const std::filesystem::path& filePath) {
    LoadedImage result;
    const std::string displayPath = utf8FromPath(filePath);
    if (filePath.empty()) {
        result.error = "Invalid file path";
        return result;
    }
    FILE* file = openFilePortable(filePath, "rb");
    if (file == nullptr) {
        result.error = "Could not open file: " + displayPath;
        return result;
    }
    int channels = 0;
    stbi_set_flip_vertically_on_load(false);
    result.pixels = stbi_load_from_file(file, &result.width, &result.height, &channels, 4);
    std::fclose(file);
    if (result.pixels == nullptr || result.width <= 0 || result.height <= 0) {
        result.release();
        const char* reason = stbi_failure_reason();
        result.error = "Could not decode image " + displayPath + (reason ? (": " + std::string(reason)) : "");
    }
    return result;
}

std::vector<uint8_t> resizeRgbaSrgb(
        const unsigned char* srcPixels, const int srcWidth, const int srcHeight,
        const int dstWidth, const int dstHeight) {
    std::vector<uint8_t> out(static_cast<size_t>(dstWidth) * static_cast<size_t>(dstHeight) * 4u);
    if (srcPixels == nullptr || srcWidth <= 0 || srcHeight <= 0 || dstWidth <= 0 || dstHeight <= 0) {
        return {};
    }
    if (!stbir_resize_uint8_srgb(
            srcPixels, srcWidth, srcHeight, srcWidth * 4,
            out.data(), dstWidth, dstHeight, dstWidth * 4,
            STBIR_RGBA)) {
        return {};
    }
    return out;
}

bool writePngFileAtomic(const std::filesystem::path& targetPath, const uint8_t* rgba, const int width, const int height) {
    if (rgba == nullptr || width <= 0 || height <= 0 || targetPath.empty()) return false;

    std::error_code ec;
    const std::filesystem::path parent = targetPath.parent_path();
    if (!parent.empty()) {
        std::filesystem::create_directories(parent, ec);
        if (ec) return false;
    }

    const uint64_t nonce = tempFileCounter.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path tempPath = targetPath;
    tempPath += ".tmp." + std::to_string(nonce);

    FILE* file = openFilePortable(tempPath, "wb");
    if (file == nullptr) return false;

    // Compression level 1 gives ~4x faster PNG writes for small 256px thumbnails.
    stbi_write_png_compression_level = 1;
    const int ok = stbi_write_png_to_func(writeChunkToFile, file, width, height, 4, rgba, width * 4);
    const bool flushOk = (std::fflush(file) == 0);
    std::fclose(file);

    if (!ok || !flushOk) {
        std::filesystem::remove(tempPath, ec);
        return false;
    }

    std::filesystem::rename(tempPath, targetPath, ec);
    if (ec) {
        // On Windows rename may fail if target already exists from another thread; replace cleanly.
        ec.clear();
        std::filesystem::remove(targetPath, ec);
        ec.clear();
        std::filesystem::rename(tempPath, targetPath, ec);
        if (ec) {
            std::filesystem::remove(tempPath, ec);
            return false;
        }
    }
    return true;
}

bool probeImageDimensions(const std::filesystem::path& filePath, int& width, int& height, int& channels) {
    width = 0;
    height = 0;
    channels = 0;
    if (filePath.empty()) return false;
    FILE* file = openFilePortable(filePath, "rb");
    if (file == nullptr) return false;
    const int ok = stbi_info_from_file(file, &width, &height, &channels);
    std::fclose(file);
    return ok != 0 && width > 0 && height > 0;
}

std::optional<std::string> inflateZlibBytes(const uint8_t* data, const size_t size) {
    if (data == nullptr || size == 0 || size > 16u * 1024u * 1024u) return std::nullopt;
    int outLen = 0;
    const int guess = static_cast<int>(std::min<size_t>(size * 4u + 256u, 4u * 1024u * 1024u));
    char* inflated = stbi_zlib_decode_malloc_guesssize_headerflag(
            reinterpret_cast<const char*>(data), static_cast<int>(size), guess, &outLen, 1);
    if (inflated == nullptr || outLen < 0) {
        if (inflated != nullptr) stbi_image_free(inflated);
        return std::nullopt;
    }
    std::string result(inflated, static_cast<size_t>(outLen));
    stbi_image_free(inflated);
    return result;
}
