#include "media/image_io.hpp"

#include "core/file_utils.hpp"
#include "platform/platform.hpp"

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#define STB_IMAGE_RESIZE_IMPLEMENTATION
#include <stb_image_resize2.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include <webp/decode.h>
#include <webp/demux.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <string_view>
#include <vector>

namespace {

constexpr size_t MAX_ANIMATION_BYTES = 256u * 1024u * 1024u;
constexpr int MAX_ANIMATION_FRAMES = 600;

struct FileCloser {
    void operator()(FILE* file) const noexcept {
        if (file != nullptr) {
            std::fclose(file);
        }
    }
};
using UniqueFile = std::unique_ptr<FILE, FileCloser>;

struct WebPAnimDecoderDeleter {
    void operator()(WebPAnimDecoder* dec) const noexcept {
        if (dec != nullptr) {
            WebPAnimDecoderDelete(dec);
        }
    }
};
using WebPAnimDecoderPtr = std::unique_ptr<WebPAnimDecoder, WebPAnimDecoderDeleter>;

void initStbiLoadDefaults() {
    static std::once_flag flag;
    std::call_once(flag, []() {
        stbi_set_flip_vertically_on_load(false);
    });
}

void initStbiWriteDefaults() {
    static std::once_flag flag;
    std::call_once(flag, []() {
        // Compression level 1 gives ~4x faster PNG writes for small 256px thumbnails.
        stbi_write_png_compression_level = 1;
    });
}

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

bool readAllBytes(const std::filesystem::path& filePath, std::vector<uint8_t>& out, const size_t maxBytes = 512u * 1024u * 1024u) {
    out.clear();
    UniqueFile file(openFilePortable(filePath, "rb"));
    if (!file) return false;
    if (std::fseek(file.get(), 0, SEEK_END) != 0) {
        return false;
    }
    const long long fileSize =
#ifdef _WIN32
            _ftelli64(file.get());
#else
            static_cast<long long>(std::ftell(file.get()));
#endif
    if (fileSize <= 0 || static_cast<uint64_t>(fileSize) > maxBytes) {
        return false;
    }
    std::rewind(file.get());
    out.resize(static_cast<size_t>(fileSize));
    const size_t readBytes = std::fread(out.data(), 1, out.size(), file.get());
    file.reset();
    out.resize(readBytes);
    return !out.empty();
}

struct PngWriteCtx {
    FILE* file = nullptr;
    bool failed = false;
    std::vector<uint8_t> injectAfterIhdr;
    size_t writtenBytes = 0;
    bool injected = false;
};

uint32_t pngCrc32(const uint8_t* data, const size_t len) {
    static const auto table = []() {
        std::array<uint32_t, 256> t{};
        for (uint32_t n = 0; n < 256; n++) {
            uint32_t c = n;
            for (int k = 0; k < 8; k++) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            t[n] = c;
        }
        return t;
    }();
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

std::vector<uint8_t> buildPngStampTextChunk(const file_utils::FileStamp& stamp) {
    if (!stamp.valid) return {};
    static constexpr const char kKey[] = "epsydo_stamp";
    const std::string val = std::to_string(stamp.mtimeTicks) + ":" + std::to_string(stamp.size);
    const size_t payloadLen = (sizeof(kKey) - 1u) + 1u + val.size();  // keyword + NUL + text
    std::vector<uint8_t> chunk;
    chunk.reserve(12u + payloadLen);
    auto pushBe32 = [&](const uint32_t v) {
        chunk.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
        chunk.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        chunk.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        chunk.push_back(static_cast<uint8_t>(v & 0xFFu));
    };
    pushBe32(static_cast<uint32_t>(payloadLen));
    const size_t typeStart = chunk.size();
    chunk.push_back('t');
    chunk.push_back('E');
    chunk.push_back('X');
    chunk.push_back('t');
    chunk.insert(chunk.end(), kKey, kKey + (sizeof(kKey) - 1u));
    chunk.push_back(0);
    chunk.insert(chunk.end(), val.begin(), val.end());
    const uint32_t crc = pngCrc32(chunk.data() + typeStart, chunk.size() - typeStart);
    pushBe32(crc);
    return chunk;
}

void writeChunkToFile(void* context, void* data, const int size) {
    auto* ctx = static_cast<PngWriteCtx*>(context);
    if (ctx == nullptr || ctx->file == nullptr || ctx->failed) return;
    if (size <= 0) return;
    if (data == nullptr) {
        ctx->failed = true;
        return;
    }
    const auto* bytes = static_cast<const uint8_t*>(data);
    const size_t expected = static_cast<size_t>(size);
    // PNG signature (8 bytes) + IHDR chunk (4 len + 4 type + 13 data + 4 CRC = 25 bytes) = 33 bytes.
    constexpr size_t kAfterIhdrOffset = 33u;
    if (!ctx->injected && !ctx->injectAfterIhdr.empty() &&
        ctx->writtenBytes <= kAfterIhdrOffset &&
        ctx->writtenBytes + expected >= kAfterIhdrOffset) {
        const size_t firstPart = kAfterIhdrOffset - ctx->writtenBytes;
        if (firstPart > 0 && std::fwrite(bytes, 1, firstPart, ctx->file) != firstPart) {
            ctx->failed = true;
            return;
        }
        if (std::fwrite(ctx->injectAfterIhdr.data(), 1, ctx->injectAfterIhdr.size(), ctx->file) !=
            ctx->injectAfterIhdr.size()) {
            ctx->failed = true;
            return;
        }
        ctx->injected = true;
        const size_t secondPart = expected - firstPart;
        if (secondPart > 0 && std::fwrite(bytes + firstPart, 1, secondPart, ctx->file) != secondPart) {
            ctx->failed = true;
            return;
        }
        ctx->writtenBytes += expected;
        return;
    }
    if (std::fwrite(bytes, 1, expected, ctx->file) != expected) {
        ctx->failed = true;
        return;
    }
    ctx->writtenBytes += expected;
}

bool isWebpHeader(const uint8_t* data, const size_t size) {
    return size >= 12 &&
           std::memcmp(data, "RIFF", 4) == 0 &&
           std::memcmp(data + 8, "WEBP", 4) == 0;
}

bool isGifHeader(const uint8_t* data, const size_t size) {
    return size >= 6 &&
           (std::memcmp(data, "GIF87a", 6) == 0 || std::memcmp(data, "GIF89a", 6) == 0);
}

bool isJpegHeader(const uint8_t* data, const size_t size) {
    return size >= 2 && data[0] == 0xFF && data[1] == 0xD8;
}

uint16_t readU16(const uint8_t* p, const bool le) {
    return le ? static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8))
              : static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readU32(const uint8_t* p, const bool le) {
    return le ? (static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
                 (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24))
              : ((static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                 (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]));
}

// Parses EXIF IFD0 Orientation tag (1..8) from a raw TIFF block. Returns 1 if absent/invalid.
int readExifOrientationFromTiff(const uint8_t* tiff, const size_t len) {
    if (tiff == nullptr || len < 8) return 1;
    bool le = false;
    if (tiff[0] == 'I' && tiff[1] == 'I' && readU16(tiff + 2, true) == 42) {
        le = true;
    } else if (tiff[0] == 'M' && tiff[1] == 'M' && readU16(tiff + 2, false) == 42) {
        le = false;
    } else {
        return 1;
    }
    const uint32_t ifd0 = readU32(tiff + 4, le);
    if (static_cast<size_t>(ifd0) + 2u > len) return 1;
    const uint16_t count = readU16(tiff + ifd0, le);
    for (uint16_t i = 0; i < count; i++) {
        const size_t entry = static_cast<size_t>(ifd0) + 2u + static_cast<size_t>(i) * 12u;
        if (entry + 12u > len) break;
        const uint16_t tag = readU16(tiff + entry, le);
        if (tag == 0x0112) {  // Orientation
            const uint16_t type = readU16(tiff + entry + 2, le);
            if (type == 3) {  // SHORT
                const uint16_t val = readU16(tiff + entry + 8, le);
                if (val >= 1 && val <= 8) return static_cast<int>(val);
            }
            break;
        }
    }
    return 1;
}

// Scans JPEG APP1 segments for EXIF Orientation (1..8).
int readJpegExifOrientation(const uint8_t* data, const size_t size) {
    if (!isJpegHeader(data, size)) return 1;
    size_t pos = 2;
    while (pos + 4 <= size) {
        if (data[pos] != 0xFF) break;
        while (pos < size && data[pos] == 0xFF) pos++;
        if (pos >= size) break;
        const uint8_t marker = data[pos++];
        if (marker == 0xD9 || marker == 0xDA) break;  // EOI or SOS
        if (marker == 0x00 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
        if (pos + 2 > size) break;
        const uint16_t segLen = static_cast<uint16_t>((static_cast<uint16_t>(data[pos]) << 8) | data[pos + 1]);
        if (segLen < 2 || pos + segLen > size) break;
        if (marker == 0xE1 && segLen >= 16) {  // APP1
            const uint8_t* payload = data + pos + 2;
            const size_t payloadLen = static_cast<size_t>(segLen) - 2u;
            if (payloadLen > 6 && std::memcmp(payload, "Exif\0\0", 6) == 0) {
                const int orient = readExifOrientationFromTiff(payload + 6, payloadLen - 6);
                if (orient >= 1 && orient <= 8) return orient;
            }
        }
        pos += segLen;
    }
    return 1;
}

// Transforms RGBA8 pixels in-place according to EXIF Orientation (2..8).
void applyExifOrientation(LoadedImage& img, const int orientation) {
    if (orientation <= 1 || orientation > 8 || img.pixels == nullptr || img.width <= 0 || img.height <= 0) {
        return;
    }
    const int srcW = img.width;
    const int srcH = img.height;
    const bool swapsDims = (orientation >= 5 && orientation <= 8);
    const int dstW = swapsDims ? srcH : srcW;
    const int dstH = swapsDims ? srcW : srcH;

    const size_t byteCount = static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u;
    auto* dst = static_cast<unsigned char*>(std::malloc(byteCount));
    if (dst == nullptr) return;

    const unsigned char* src = img.pixels;
    for (int y = 0; y < srcH; y++) {
        for (int x = 0; x < srcW; x++) {
            int dx = x;
            int dy = y;
            switch (orientation) {
                case 2: dx = srcW - 1 - x; dy = y; break;              // Flip H
                case 3: dx = srcW - 1 - x; dy = srcH - 1 - y; break;   // Rotate 180
                case 4: dx = x; dy = srcH - 1 - y; break;              // Flip V
                case 5: dx = y; dy = x; break;                         // Transpose
                case 6: dx = srcH - 1 - y; dy = x; break;              // Rotate 90 CW
                case 7: dx = srcH - 1 - y; dy = srcW - 1 - x; break;   // Transverse
                case 8: dx = y; dy = srcW - 1 - x; break;              // Rotate 90 CCW
                default: break;
            }
            const size_t srcOff = (static_cast<size_t>(y) * static_cast<size_t>(srcW) + static_cast<size_t>(x)) * 4u;
            const size_t dstOff = (static_cast<size_t>(dy) * static_cast<size_t>(dstW) + static_cast<size_t>(dx)) * 4u;
            std::memcpy(dst + dstOff, src + srcOff, 4u);
        }
    }

    img.release();
    img.pixels = dst;
    img.allocator = LoadedImage::PixelAllocator::Malloc;
    img.width = dstW;
    img.height = dstH;
}

LoadedImage decodeWebpBuffer(const uint8_t* data, const size_t size, const std::string& displayPath, const bool decodeAnimation) {
    LoadedImage result;
    WebPBitstreamFeatures features{};
    if (WebPGetFeatures(data, size, &features) != VP8_STATUS_OK) {
        result.error = "Could not parse WebP image: " + displayPath;
        return result;
    }

    if (features.has_animation) {
        WebPData webpData{data, size};
        WebPAnimDecoderOptions opt;
        WebPAnimDecoderOptionsInit(&opt);
        opt.color_mode = MODE_RGBA;
        opt.use_threads = 1;

        WebPAnimDecoderPtr dec(WebPAnimDecoderNew(&webpData, &opt));
        if (!dec) {
            result.error = "Could not initialize WebP animation decoder: " + displayPath;
            return result;
        }

        WebPAnimInfo animInfo{};
        if (!WebPAnimDecoderGetInfo(dec.get(), &animInfo) || animInfo.canvas_width == 0 || animInfo.canvas_height == 0) {
            result.error = "Invalid WebP animation header: " + displayPath;
            return result;
        }

        const int w = static_cast<int>(animInfo.canvas_width);
        const int h = static_cast<int>(animInfo.canvas_height);
        const size_t frameBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;

        LoadedAnimation anim;
        anim.width = w;
        anim.height = h;
        int prevTimestamp = 0;
        size_t totalAlloc = 0;
        bool exceededLimit = false;

        while (WebPAnimDecoderHasMoreFrames(dec.get())) {
            uint8_t* buf = nullptr;
            int timestamp = 0;
            if (!WebPAnimDecoderGetNext(dec.get(), &buf, &timestamp) || buf == nullptr) break;
            const int delayMs = std::max(16, timestamp - prevTimestamp);
            prevTimestamp = timestamp;

            if (result.pixels == nullptr) {
                result.pixels = static_cast<unsigned char*>(std::malloc(frameBytes));
                if (result.pixels != nullptr) {
                    std::memcpy(result.pixels, buf, frameBytes);
                    result.allocator = LoadedImage::PixelAllocator::Malloc;
                    result.width = w;
                    result.height = h;
                }
                if (!decodeAnimation) {
                    break;
                }
            }

            if (decodeAnimation && !exceededLimit) {
                if (static_cast<int>(anim.frames.size()) >= MAX_ANIMATION_FRAMES ||
                    totalAlloc + frameBytes > MAX_ANIMATION_BYTES) {
                    exceededLimit = true;
                    anim.frames.clear();
                    break;
                }
                AnimationFrame frame;
                frame.rgba.assign(buf, buf + frameBytes);
                frame.delayMs = delayMs;
                anim.frames.push_back(std::move(frame));
                totalAlloc += frameBytes;
            }
        }
        dec.reset();

        if (result.pixels == nullptr) {
            result.error = "Could not decode WebP animation frame: " + displayPath;
            return result;
        }
        if (decodeAnimation && anim.frames.size() > 1) {
            result.animation = std::move(anim);
        }
        return result;
    }

    int w = 0;
    int h = 0;
    uint8_t* rgba = WebPDecodeRGBA(data, size, &w, &h);
    if (rgba == nullptr || w <= 0 || h <= 0) {
        if (rgba != nullptr) WebPFree(rgba);
        result.error = "Could not decode WebP image: " + displayPath;
        return result;
    }
    result.pixels = rgba;
    result.allocator = LoadedImage::PixelAllocator::WebP;
    result.width = w;
    result.height = h;
    return result;
}

// Zero-allocation GIF header + block pre-scan to check logical screen size and frame count
// before letting stbi_load_gif_from_memory expand every frame into memory.
bool prescanGifAnimationWithinLimits(const uint8_t* data, const size_t size, bool& outHasMultipleFrames) {
    outHasMultipleFrames = false;
    if (data == nullptr || size < 14) return false;
    if (std::memcmp(data, "GIF87a", 6) != 0 && std::memcmp(data, "GIF89a", 6) != 0) return false;

    const uint64_t width = static_cast<uint64_t>(data[6]) | (static_cast<uint64_t>(data[7]) << 8);
    const uint64_t height = static_cast<uint64_t>(data[8]) | (static_cast<uint64_t>(data[9]) << 8);
    if (width == 0 || height == 0) return false;
    const uint64_t frameBytes = width * height * 4ull;
    if (frameBytes == 0 || frameBytes > MAX_ANIMATION_BYTES) return false;

    size_t pos = 13;
    if ((data[10] & 0x80u) != 0) {
        const size_t gctEntries = size_t{1} << ((data[10] & 0x07u) + 1u);
        const size_t gctBytes = gctEntries * 3u;
        if (pos + gctBytes > size) return false;
        pos += gctBytes;
    }

    auto skipSubBlocks = [&]() -> bool {
        while (pos < size) {
            const uint8_t blockLen = data[pos++];
            if (blockLen == 0) return true;
            if (pos + blockLen > size) return false;
            pos += blockLen;
        }
        return false;
    };

    int frameCount = 0;
    while (pos < size) {
        const uint8_t intro = data[pos++];
        if (intro == 0x3Bu) {  // Trailer
            break;
        }
        if (intro == 0x2Cu) {  // Image Descriptor
            if (pos + 9 > size) return false;
            const uint8_t packed = data[pos + 8];
            pos += 9;
            if ((packed & 0x80u) != 0) {
                const size_t lctEntries = size_t{1} << ((packed & 0x07u) + 1u);
                const size_t lctBytes = lctEntries * 3u;
                if (pos + lctBytes > size) return false;
                pos += lctBytes;
            }
            if (pos >= size) return false;
            pos++;  // LZW minimum code size
            if (!skipSubBlocks()) return false;

            frameCount++;
            if (frameCount > MAX_ANIMATION_FRAMES ||
                static_cast<uint64_t>(frameCount) > (MAX_ANIMATION_BYTES / frameBytes)) {
                return false;
            }
        } else if (intro == 0x21u) {  // Extension
            if (pos >= size) return false;
            pos++;  // Extension label
            if (!skipSubBlocks()) return false;
        } else if (intro == 0x00u) {
            continue;  // Padding
        } else {
            return false;
        }
    }

    outHasMultipleFrames = (frameCount > 1);
    return frameCount > 0;
}

LoadedImage decodeGifBuffer(const uint8_t* data, const size_t size, const std::string& displayPath, const bool decodeAnimation) {
    LoadedImage result;
    bool hasMultipleFrames = false;
    if (decodeAnimation && prescanGifAnimationWithinLimits(data, size, hasMultipleFrames) && hasMultipleFrames) {
        int* delays = nullptr;
        int w = 0;
        int h = 0;
        int frameCount = 0;
        int comp = 0;
        initStbiLoadDefaults();
        unsigned char* allFrames = stbi_load_gif_from_memory(
                data, static_cast<int>(size), &delays, &w, &h, &frameCount, &comp, 4);
        if (allFrames != nullptr && w > 0 && h > 0 && frameCount > 0) {
            const size_t frameBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
            result.pixels = static_cast<unsigned char*>(std::malloc(frameBytes));
            if (result.pixels != nullptr) {
                std::memcpy(result.pixels, allFrames, frameBytes);
                result.allocator = LoadedImage::PixelAllocator::Malloc;
                result.width = w;
                result.height = h;
            }
            if (frameCount > 1 && frameCount <= MAX_ANIMATION_FRAMES &&
                static_cast<uint64_t>(frameCount) * frameBytes <= MAX_ANIMATION_BYTES) {
                LoadedAnimation anim;
                anim.width = w;
                anim.height = h;
                anim.frames.reserve(static_cast<size_t>(frameCount));
                for (int i = 0; i < frameCount; i++) {
                    AnimationFrame f;
                    const uint8_t* ptr = allFrames + static_cast<size_t>(i) * frameBytes;
                    f.rgba.assign(ptr, ptr + frameBytes);
                    const int rawDelay = (delays != nullptr) ? delays[i] : 100;
                    f.delayMs = (rawDelay <= 10) ? 100 : rawDelay;
                    anim.frames.push_back(std::move(f));
                }
                result.animation = std::move(anim);
            }
            stbi_image_free(allFrames);
            if (delays != nullptr) stbi_image_free(delays);
            if (result.pixels != nullptr) return result;
        } else {
            if (allFrames != nullptr) stbi_image_free(allFrames);
            if (delays != nullptr) stbi_image_free(delays);
        }
    }

    int channels = 0;
    initStbiLoadDefaults();
    result.pixels = stbi_load_from_memory(data, static_cast<int>(size), &result.width, &result.height, &channels, 4);
    result.allocator = LoadedImage::PixelAllocator::Stbi;
    if (result.pixels == nullptr || result.width <= 0 || result.height <= 0) {
        result.release();
        const char* reason = stbi_failure_reason();
        result.error = "Could not decode image " + displayPath + (reason ? (": " + std::string(reason)) : "");
    }
    return result;
}

}  // namespace

void LoadedImage::release() {
    if (pixels != nullptr) {
        switch (allocator) {
            case PixelAllocator::Stbi:
                stbi_image_free(pixels);
                break;
            case PixelAllocator::WebP:
                WebPFree(pixels);
                break;
            case PixelAllocator::Malloc:
                std::free(pixels);
                break;
        }
        pixels = nullptr;
        allocator = PixelAllocator::Stbi;
    }
}

std::filesystem::path pathFromUtf8(const std::string& utf8) {
    return std::filesystem::path(
            std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string utf8FromPath(const std::filesystem::path& path) {
    return file_utils::utf8FromPath(path);
}

std::filesystem::path resolveFullPath(const std::filesystem::path& filePath) {
    return file_utils::resolveFullPath(filePath);
}

std::filesystem::path resolveFullPathKeepLink(const std::filesystem::path& filePath) {
    return file_utils::resolveFullPathKeepLink(filePath);
}

LoadedImage decodeImageFile(const std::filesystem::path& filePath, const bool decodeAnimation) {
    LoadedImage result;
    try {
    const std::string displayPath = utf8FromPath(filePath);
    if (filePath.empty()) {
        result.error = "Invalid file path";
        return result;
    }

    std::vector<uint8_t> bytes;
    if (!readAllBytes(filePath, bytes)) {
        result.error = "Could not open file: " + displayPath;
        return result;
    }

    if (isWebpHeader(bytes.data(), bytes.size())) {
        return decodeWebpBuffer(bytes.data(), bytes.size(), displayPath, decodeAnimation);
    }

    if (isGifHeader(bytes.data(), bytes.size())) {
        return decodeGifBuffer(bytes.data(), bytes.size(), displayPath, decodeAnimation);
    }

    int orientation = 1;
    if (isJpegHeader(bytes.data(), bytes.size())) {
        orientation = readJpegExifOrientation(bytes.data(), bytes.size());
    }

    int channels = 0;
    initStbiLoadDefaults();
    result.pixels = stbi_load_from_memory(
            bytes.data(), static_cast<int>(bytes.size()), &result.width, &result.height, &channels, 4);
    result.allocator = LoadedImage::PixelAllocator::Stbi;
    if (result.pixels == nullptr || result.width <= 0 || result.height <= 0 ||
        result.width > 65536 || result.height > 65536) {
        result.release();
        const char* reason = stbi_failure_reason();
        result.error = "Could not decode image " + displayPath + (reason ? (": " + std::string(reason)) : "");
        return result;
    }

    if (orientation >= 2 && orientation <= 8) {
        applyExifOrientation(result, orientation);
    }
    return result;
    } catch (const std::exception& e) {
        result.release();
        result.error = std::string("Image decode exception: ") + e.what();
        return result;
    } catch (...) {
        result.release();
        result.error = "Unknown image decode exception";
        return result;
    }
}

LoadedImage decodeImageMemory(const uint8_t* data, const size_t size) {
    LoadedImage result;
    if (data == nullptr || size == 0 || size > static_cast<size_t>(std::numeric_limits<int>::max())) {
        result.error = "Invalid image memory buffer";
        return result;
    }
    try {
        if (isWebpHeader(data, size)) {
            return decodeWebpBuffer(data, size, "<memory>", false);
        }
        int channels = 0;
        initStbiLoadDefaults();
        result.pixels = stbi_load_from_memory(
                data, static_cast<int>(size), &result.width, &result.height, &channels, 4);
        result.allocator = LoadedImage::PixelAllocator::Stbi;
        if (result.pixels == nullptr || result.width <= 0 || result.height <= 0 ||
            result.width > 65536 || result.height > 65536) {
            result.release();
            const char* reason = stbi_failure_reason();
            result.error = reason ? std::string(reason) : "Could not decode image buffer";
        }
        return result;
    } catch (...) {
        result.release();
        result.error = "Image memory decode exception";
        return result;
    }
}

std::vector<uint8_t> resizeRgbaSrgb(
        const unsigned char* srcPixels, const int srcWidth, const int srcHeight,
        const int dstWidth, const int dstHeight) {
    try {
        if (srcPixels == nullptr || srcWidth <= 0 || srcHeight <= 0 ||
            dstWidth <= 0 || dstHeight <= 0 ||
            srcWidth > 65536 || srcHeight > 65536 ||
            dstWidth > 16384 || dstHeight > 16384) {
            return {};
        }
        std::vector<uint8_t> out(static_cast<size_t>(dstWidth) * static_cast<size_t>(dstHeight) * 4u);
        if (!stbir_resize_uint8_srgb(
                srcPixels, srcWidth, srcHeight, srcWidth * 4,
                out.data(), dstWidth, dstHeight, dstWidth * 4,
                STBIR_RGBA)) {
            return {};
        }
        return out;
    } catch (...) {
        return {};
    }
}

bool writePngFileAtomic(
        const std::filesystem::path& targetPath,
        const uint8_t* rgba,
        const int width,
        const int height,
        const std::optional<file_utils::FileStamp>& sourceStamp) {
    std::filesystem::path tempPath;
    try {
        if (rgba == nullptr || width <= 0 || height <= 0 || width > 16384 || height > 16384 || targetPath.empty()) {
            return false;
        }

        std::error_code ec;
        const std::filesystem::path parent = targetPath.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) return false;
        }

        tempPath = file_utils::makeUniqueTempPath(targetPath);

        UniqueFile file(openFilePortable(tempPath, "wb"));
        if (!file) return false;

        initStbiWriteDefaults();
        PngWriteCtx ctx{file.get(), false};
        if (sourceStamp.has_value() && sourceStamp->valid) {
            ctx.injectAfterIhdr = buildPngStampTextChunk(*sourceStamp);
        }
        const int ok = stbi_write_png_to_func(writeChunkToFile, &ctx, width, height, 4, rgba, width * 4);
        const bool writeOk = (ok != 0) && !ctx.failed && (std::fflush(file.get()) == 0) && (std::ferror(file.get()) == 0);
        const bool closeOk = (std::fclose(file.release()) == 0);

        if (!writeOk || !closeOk) {
            std::filesystem::remove(tempPath, ec);
            return false;
        }

        if (!platform::replaceFileAtomic(tempPath, targetPath)) {
            std::filesystem::remove(tempPath, ec);
            return false;
        }
        return true;
    } catch (...) {
        if (!tempPath.empty()) {
            std::error_code ec;
            std::filesystem::remove(tempPath, ec);
        }
        return false;
    }
}

file_utils::FileStamp readPngFileStamp(const std::filesystem::path& pngPath) {
    file_utils::FileStamp stamp;
    if (pngPath.empty()) return stamp;
    UniqueFile file(openFilePortable(pngPath, "rb"));
    if (!file) return stamp;

    uint8_t buf[256]{};
    const size_t n = std::fread(buf, 1, sizeof(buf), file.get());
    static constexpr uint8_t kPngSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    if (n < 33u || std::memcmp(buf, kPngSig, 8) != 0) return stamp;

    auto readBe32 = [&](const size_t off) -> uint32_t {
        return (static_cast<uint32_t>(buf[off]) << 24) |
               (static_cast<uint32_t>(buf[off + 1]) << 16) |
               (static_cast<uint32_t>(buf[off + 2]) << 8) |
               static_cast<uint32_t>(buf[off + 3]);
    };

    size_t pos = 8u;
    while (pos + 12u <= n) {
        const uint32_t len = readBe32(pos);
        const char* type = reinterpret_cast<const char*>(buf + pos + 4u);
        const size_t dataStart = pos + 8u;
        if (std::memcmp(type, "IDAT", 4) == 0 || std::memcmp(type, "IEND", 4) == 0) {
            break;
        }
        if (dataStart + static_cast<size_t>(len) + 4u > n) {
            break;
        }
        if (std::memcmp(type, "tEXt", 4) == 0 && len > 14u && len < 160u) {
            static constexpr const char kKey[] = "epsydo_stamp";
            constexpr size_t kKeyLen = sizeof(kKey) - 1u;
            if (std::memcmp(buf + dataStart, kKey, kKeyLen) == 0 && buf[dataStart + kKeyLen] == 0) {
                const char* valStart = reinterpret_cast<const char*>(buf + dataStart + kKeyLen + 1u);
                const size_t valLen = static_cast<size_t>(len) - (kKeyLen + 1u);
                const std::string val(valStart, valLen);
                const size_t colon = val.find(':');
                if (colon != std::string::npos && colon > 0 && colon + 1u < val.size()) {
                    try {
                        const int64_t mtime = std::stoll(val.substr(0, colon));
                        const uint64_t sz = std::stoull(val.substr(colon + 1u));
                        stamp.valid = true;
                        stamp.mtimeTicks = mtime;
                        stamp.size = sz;
                        return stamp;
                    } catch (...) {
                        return {};
                    }
                }
            }
        }
        pos = dataStart + static_cast<size_t>(len) + 4u;
    }
    return stamp;
}

bool probeImageDimensions(const std::filesystem::path& filePath, int& width, int& height, int& channels) {
    width = 0;
    height = 0;
    channels = 0;
    if (filePath.empty()) return false;

    UniqueFile file(openFilePortable(filePath, "rb"));
    if (!file) return false;

    uint8_t header[64]{};
    const size_t readHdr = std::fread(header, 1, sizeof(header), file.get());
    if (isWebpHeader(header, readHdr)) {
        file.reset();
        WebPBitstreamFeatures features{};
        if (WebPGetFeatures(header, readHdr, &features) == VP8_STATUS_OK &&
            features.width > 0 && features.height > 0) {
            width = features.width;
            height = features.height;
            channels = features.has_alpha ? 4 : 3;
            return true;
        }
        std::vector<uint8_t> bytes;
        if (readAllBytes(filePath, bytes) && WebPGetInfo(bytes.data(), bytes.size(), &width, &height) != 0) {
            channels = 4;
            return width > 0 && height > 0;
        }
        return false;
    }

    std::rewind(file.get());
    const int ok = stbi_info_from_file(file.get(), &width, &height, &channels);
    if (ok != 0 && width > 0 && height > 0 && isJpegHeader(header, readHdr)) {
        // Check first 64KB for EXIF Orientation so probed dimensions match auto-oriented pixels.
        std::rewind(file.get());
        std::vector<uint8_t> headBuf(65536);
        const size_t got = std::fread(headBuf.data(), 1, headBuf.size(), file.get());
        const int orient = readJpegExifOrientation(headBuf.data(), got);
        if (orient >= 5 && orient <= 8) {
            std::swap(width, height);
        }
    }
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

bool isSupportedVideoExtension(const std::filesystem::path& p) {
    return file_utils::isVideoPath(p);
}

bool isSupportedAudioExtension(const std::filesystem::path& p) {
    return file_utils::isAudioPath(p);
}

PerceptualHash computePerceptualDHash(const uint8_t* rgba, const int width, const int height) {
    PerceptualHash out;
    if (rgba == nullptr || width < 4 || height < 4) return out;

    auto sampleGrid = [&](const int gw, const int gh, std::vector<float>& gray) {
        gray.assign(static_cast<size_t>(gw) * static_cast<size_t>(gh), 0.0f);
        for (int gy = 0; gy < gh; gy++) {
            const int y0 = (gy * height) / gh;
            const int y1 = std::max(y0 + 1, ((gy + 1) * height) / gh);
            const int stepY = std::max(1, (y1 - y0) / 8);
            for (int gx = 0; gx < gw; gx++) {
                const int x0 = (gx * width) / gw;
                const int x1 = std::max(x0 + 1, ((gx + 1) * width) / gw);
                const int stepX = std::max(1, (x1 - x0) / 8);
                double sum = 0.0;
                int cnt = 0;
                for (int y = y0; y < y1; y += stepY) {
                    const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
                    for (int x = x0; x < x1; x += stepX) {
                        const size_t o = rowOff + static_cast<size_t>(x) * 4u;
                        const double a = static_cast<double>(rgba[o + 3]) / 255.0;
                        const double r = rgba[o + 0] * a;
                        const double g = rgba[o + 1] * a;
                        const double b = rgba[o + 2] * a;
                        sum += 0.299 * r + 0.587 * g + 0.114 * b;
                        cnt++;
                    }
                }
                gray[static_cast<size_t>(gy) * static_cast<size_t>(gw) + static_cast<size_t>(gx)] =
                        cnt > 0 ? static_cast<float>(sum / static_cast<double>(cnt)) : 0.0f;
            }
        }
    };

    std::vector<float> hGrid;
    sampleGrid(9, 8, hGrid);
    uint64_t hBits = 0;
    int bit = 0;
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            if (hGrid[static_cast<size_t>(y) * 9u + static_cast<size_t>(x + 1)] >
                hGrid[static_cast<size_t>(y) * 9u + static_cast<size_t>(x)]) {
                hBits |= (1ULL << bit);
            }
            bit++;
        }
    }

    std::vector<float> vGrid;
    sampleGrid(8, 9, vGrid);
    uint64_t vBits = 0;
    bit = 0;
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            if (vGrid[static_cast<size_t>(y + 1) * 8u + static_cast<size_t>(x)] >
                vGrid[static_cast<size_t>(y) * 8u + static_cast<size_t>(x)]) {
                vBits |= (1ULL << bit);
            }
            bit++;
        }
    }

    out.hBits = hBits;
    out.vBits = vBits;
    out.valid = true;
    return out;
}

int perceptualHashDistance(const PerceptualHash& a, const PerceptualHash& b) {
    if (!a.valid || !b.valid) return 128;
    return static_cast<int>(std::popcount(a.hBits ^ b.hBits) + std::popcount(a.vBits ^ b.vBits));
}

uint16_t computeDominantColorMask(const uint8_t* rgba, const int width, const int height) {
    if (rgba == nullptr || width <= 0 || height <= 0) return 0;

    int counts[9] = {};  // 0:Red, 1:Orange, 2:Yellow, 3:Green, 4:Cyan, 5:Blue, 6:Purple, 7:Dark, 8:Light
    int total = 0;

    const int stepX = std::max(1, width / 20);
    const int stepY = std::max(1, height / 20);
    for (int y = 0; y < height; y += stepY) {
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
        for (int x = 0; x < width; x += stepX) {
            const size_t o = rowOff + static_cast<size_t>(x) * 4u;
            if (rgba[o + 3] < 100) continue;
            const float r = static_cast<float>(rgba[o + 0]) / 255.0f;
            const float g = static_cast<float>(rgba[o + 1]) / 255.0f;
            const float b = static_cast<float>(rgba[o + 2]) / 255.0f;
            const float maxC = std::max({r, g, b});
            const float minC = std::min({r, g, b});
            const float delta = maxC - minC;
            const float sat = (maxC > 1e-4f) ? (delta / maxC) : 0.0f;
            const float val = maxC;

            total++;
            if (val < 0.22f) {
                counts[7]++;  // Dark
            } else if (sat < 0.17f) {
                if (val >= 0.76f) counts[8]++;  // Light
                else if (val <= 0.34f) counts[7]++;
            } else {
                float hue = 0.0f;
                if (delta > 1e-5f) {
                    if (maxC == r) hue = 60.0f * std::fmod((g - b) / delta, 6.0f);
                    else if (maxC == g) hue = 60.0f * ((b - r) / delta + 2.0f);
                    else hue = 60.0f * ((r - g) / delta + 4.0f);
                    if (hue < 0.0f) hue += 360.0f;
                }
                if (hue < 18.0f || hue >= 342.0f) counts[0]++;       // Red
                else if (hue < 42.0f) counts[1]++;                   // Orange
                else if (hue < 68.0f) counts[2]++;                   // Yellow
                else if (hue < 162.0f) counts[3]++;                  // Green
                else if (hue < 202.0f) counts[4]++;                  // Cyan
                else if (hue < 258.0f) counts[5]++;                  // Blue
                else counts[6]++;                                    // Purple/Pink
            }
        }
    }

    if (total == 0) return 0;
    uint16_t mask = 0;
    int topChromaIdx = -1;
    int topChromaCount = 0;
    for (int i = 0; i < 9; i++) {
        if (counts[i] * 100 >= total * 12) {
            mask |= static_cast<uint16_t>(1u << i);
        }
        if (i < 7 && counts[i] > topChromaCount) {
            topChromaCount = counts[i];
            topChromaIdx = i;
        }
    }
    if (topChromaIdx >= 0 && topChromaCount * 100 >= total * 6) {
        mask |= static_cast<uint16_t>(1u << topChromaIdx);
    }
    return mask;
}
