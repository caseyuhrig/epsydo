#include "thumb_generator.h"

#include "audio_waveform.h"
#include "file_utils.h"
#include "image_io.h"
#include "media_art.h"
#include "media_decode.h"
#include "platform.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>

namespace {

const std::array<float, 256>& srgbToLinearLut() {
    static const std::array<float, 256> lut = []() {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; i++) {
            const float s = static_cast<float>(i) / 255.0f;
            t[static_cast<size_t>(i)] = (s <= 0.04045f)
                    ? (s / 12.92f)
                    : std::pow((s + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return lut;
}

const std::array<uint8_t, 4096>& linearToSrgbLut() {
    static const std::array<uint8_t, 4096> lut = []() {
        std::array<uint8_t, 4096> t{};
        for (int i = 0; i < 4096; i++) {
            const float lin = static_cast<float>(i) / 4095.0f;
            const float s = (lin <= 0.0031308f)
                    ? (lin * 12.92f)
                    : (1.055f * std::pow(lin, 1.0f / 2.4f) - 0.055f);
            t[static_cast<size_t>(i)] = static_cast<uint8_t>(std::clamp(std::lround(s * 255.0f), 0l, 255l));
        }
        return t;
    }();
    return lut;
}

inline uint8_t linearToSrgbByte(const float lin, const std::array<uint8_t, 4096>& lut) {
    const int idx = static_cast<int>(std::clamp(lin, 0.0f, 1.0f) * 4095.0f + 0.5f);
    return lut[static_cast<size_t>(std::clamp(idx, 0, 4095))];
}

bool isFullyOpaqueRgba(const uint8_t* rgba, const int w, const int h) {
    if (rgba == nullptr || w <= 0 || h <= 0) return false;
    const size_t pixelCount = static_cast<size_t>(w) * static_cast<size_t>(h);
    for (size_t i = 0; i < pixelCount; i++) {
        if (rgba[i * 4u + 3u] < 250u) {
            return false;
        }
    }
    return true;
}

bool isOpaqueFullFrameThumbnail(const uint8_t* rgba, const int w, const int h) {
    if (rgba == nullptr || w < 8 || h < 8) return false;
    auto alphaAt = [&](const int x, const int y) -> uint8_t {
        return rgba[(static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u + 3u];
    };
    const int inset = std::min(2, std::min(w, h) / 4);
    if (alphaAt(inset, inset) < 240 ||
        alphaAt(w - 1 - inset, inset) < 240 ||
        alphaAt(inset, h - 1 - inset) < 240 ||
        alphaAt(w - 1 - inset, h - 1 - inset) < 240) {
        return false;
    }
    size_t borderSamples = 0;
    size_t opaqueSamples = 0;
    const int stepX = std::max(1, w / 32);
    const int stepY = std::max(1, h / 32);
    for (int x = 0; x < w; x += stepX) {
        borderSamples += 2;
        if (alphaAt(x, 0) >= 240) opaqueSamples++;
        if (alphaAt(x, h - 1) >= 240) opaqueSamples++;
    }
    for (int y = 0; y < h; y += stepY) {
        borderSamples += 2;
        if (alphaAt(0, y) >= 240) opaqueSamples++;
        if (alphaAt(w - 1, y) >= 240) opaqueSamples++;
    }
    return borderSamples > 0 && (opaqueSamples * 100u >= borderSamples * 90u);
}

bool computeBottomStripIsLight(
        const uint8_t* rgba, const int w, const int h,
        const uint8_t bgR, const uint8_t bgG, const uint8_t bgB) {
    if (rgba == nullptr || w <= 0 || h <= 0) return false;
    const int yStart = std::max(0, h - std::max(1, (h * 24) / 100));
    double lumSum = 0.0;
    size_t count = 0;
    for (int y = yStart; y < h; y++) {
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
        for (int x = 0; x < w; x++) {
            const size_t o = rowOff + static_cast<size_t>(x) * 4u;
            const double a = static_cast<double>(rgba[o + 3]) / 255.0;
            const double r = (rgba[o + 0] * a + bgR * (1.0 - a)) / 255.0;
            const double g = (rgba[o + 1] * a + bgG * (1.0 - a)) / 255.0;
            const double b = (rgba[o + 2] * a + bgB * (1.0 - a)) / 255.0;
            lumSum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
            count++;
        }
    }
    return count > 0 && (lumSum / static_cast<double>(count)) > 0.50;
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

float sdRoundBox(const float px, const float py, const float cx, const float cy,
                 const float hx, const float hy, const float r) {
    const float qx = std::abs(px - cx) - (hx - r);
    const float qy = std::abs(py - cy) - (hy - r);
    const float ox = std::max(qx, 0.0f);
    const float oy = std::max(qy, 0.0f);
    return std::hypot(ox, oy) + std::min(std::max(qx, qy), 0.0f) - r;
}

float smoothstepf(const float edge0, const float edge1, const float x) {
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

std::vector<uint8_t> renderFolderTileRgba(const std::filesystem::path& folderPath, const int dim) {
    std::vector<uint8_t> rgba(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 255);

    const float scale = static_cast<float>(dim) / 256.0f;
    constexpr float bgR = 22.0f, bgG = 24.0f, bgB = 29.0f;
    constexpr float strokeR = 232.0f, strokeG = 192.0f, strokeB = 102.0f;
    constexpr float strokeW = 4.0f;

    for (int y = 0; y < dim; y++) {
        const float py = (static_cast<float>(y) + 0.5f) / scale;
        for (int x = 0; x < dim; x++) {
            const float px = (static_cast<float>(x) + 0.5f) / scale;
            const float dBody = sdRoundBox(px, py, 128.0f, 110.0f, 76.0f, 50.0f, 10.0f);
            const float dTab = sdRoundBox(px, py, 83.0f, 61.0f, 31.0f, 17.0f, 7.0f);
            const float d = std::min(dBody, dTab);

            const float outerMask = 1.0f - smoothstepf(-0.75f, 0.75f, d);
            const float innerMask = 1.0f - smoothstepf(-strokeW - 0.75f, -strokeW + 0.75f, d);
            const float borderMask = std::clamp(outerMask - innerMask, 0.0f, 1.0f);

            const float tintAlpha = innerMask * 0.11f;
            float r = bgR * (1.0f - tintAlpha) + strokeR * tintAlpha;
            float g = bgG * (1.0f - tintAlpha) + strokeG * tintAlpha;
            float b = bgB * (1.0f - tintAlpha) + strokeB * tintAlpha;

            r = r * (1.0f - borderMask) + strokeR * borderMask;
            g = g * (1.0f - borderMask) + strokeG * borderMask;
            b = b * (1.0f - borderMask) + strokeB * borderMask;

            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(dim) + static_cast<size_t>(x)) * 4u;
            rgba[idx + 0] = static_cast<uint8_t>(std::clamp(std::lround(r), 0l, 255l));
            rgba[idx + 1] = static_cast<uint8_t>(std::clamp(std::lround(g), 0l, 255l));
            rgba[idx + 2] = static_cast<uint8_t>(std::clamp(std::lround(b), 0l, 255l));
            rgba[idx + 3] = 255;
        }
    }

    std::string label = file_utils::utf8FromPath(folderPath.filename());
    if (label.empty()) label = file_utils::utf8FromPath(folderPath);
    platform::drawCenteredTextOnRgba(
            rgba.data(), dim, dim,
            static_cast<int>(std::lround(14.0f * scale)),
            static_cast<int>(std::lround(172.0f * scale)),
            static_cast<int>(std::lround(242.0f * scale)),
            static_cast<int>(std::lround(244.0f * scale)),
            label, static_cast<int>(std::lround(22.0f * scale)), true,
            238, 241, 246, true);
    return rgba;
}

uint64_t safeFileSize(const std::filesystem::path& path) {
    std::error_code ec;
    const uintmax_t sz = std::filesystem::file_size(path, ec);
    return ec ? 0ull : static_cast<uint64_t>(sz);
}

struct MiniThumb {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
};

std::vector<uint8_t> coverCropResizeRgba(
        const uint8_t* src, const int srcW, const int srcH, const int dstW, const int dstH) {
    if (src == nullptr || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return {};
    const double srcAr = static_cast<double>(srcW) / static_cast<double>(srcH);
    const double dstAr = static_cast<double>(dstW) / static_cast<double>(dstH);

    int cropW = srcW;
    int cropH = srcH;
    if (srcAr > dstAr * 1.005) {
        cropW = std::clamp(static_cast<int>(std::lround(static_cast<double>(srcH) * dstAr)), 1, srcW);
    } else if (srcAr < dstAr * 0.995) {
        cropH = std::clamp(static_cast<int>(std::lround(static_cast<double>(srcW) / dstAr)), 1, srcH);
    }
    const int cropX = (srcW - cropW) / 2;
    const int cropY = (srcH - cropH) / 2;

    if (cropW == srcW && cropH == srcH) {
        if (srcW == dstW && srcH == dstH) {
            return std::vector<uint8_t>(src, src + static_cast<size_t>(srcW) * static_cast<size_t>(srcH) * 4u);
        }
        return resizeRgbaSrgb(src, srcW, srcH, dstW, dstH);
    }

    std::vector<uint8_t> cropped(static_cast<size_t>(cropW) * static_cast<size_t>(cropH) * 4u);
    const size_t rowBytes = static_cast<size_t>(cropW) * 4u;
    for (int y = 0; y < cropH; y++) {
        std::memcpy(
                cropped.data() + static_cast<size_t>(y) * rowBytes,
                src + (static_cast<size_t>(cropY + y) * static_cast<size_t>(srcW) + static_cast<size_t>(cropX)) * 4u,
                rowBytes);
    }
    if (cropW == dstW && cropH == dstH) {
        return cropped;
    }
    return resizeRgbaSrgb(cropped.data(), cropW, cropH, dstW, dstH);
}

// Renders an edge-to-edge transparent-background Win11-style folder icon with an angled
// short tab, lighter amber tones, full-width sharp-cornered mini-thumbnails (no side amber),
// and a golden bottom front flap sized for the folder title.
std::vector<uint8_t> renderFolderCollageRgba(const std::vector<MiniThumb>& thumbs, const int dim) {
    if (thumbs.empty() || dim < 64) return {};
    std::vector<uint8_t> rgba(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 0);

    const float scale = static_cast<float>(dim) / 512.0f;

    auto sminf = [](const float a, const float b, const float k) -> float {
        const float h = std::max(k - std::abs(a - b), 0.0f) / k;
        return std::min(a, b) - h * h * k * 0.25f;
    };
    auto smaxf = [](const float a, const float b, const float k) -> float {
        const float h = std::max(k - std::abs(a - b), 0.0f) / k;
        return std::max(a, b) + h * h * k * 0.25f;
    };

    auto blendOver = [&](const int x, const int y, const float sr, const float sg, const float sb, const float sa) {
        if (x < 0 || x >= dim || y < 0 || y >= dim || sa <= 1e-4f) return;
        const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(dim) + static_cast<size_t>(x)) * 4u;
        const float da = static_cast<float>(rgba[idx + 3]) * (1.0f / 255.0f);
        const float outA = sa + da * (1.0f - sa);
        if (outA <= 1e-5f) return;
        const float dr = static_cast<float>(rgba[idx + 0]);
        const float dg = static_cast<float>(rgba[idx + 1]);
        const float db = static_cast<float>(rgba[idx + 2]);
        const float invOutA = 1.0f / outA;
        rgba[idx + 0] = static_cast<uint8_t>(std::clamp(std::lround((sr * sa + dr * da * (1.0f - sa)) * invOutA), 0l, 255l));
        rgba[idx + 1] = static_cast<uint8_t>(std::clamp(std::lround((sg * sa + dg * da * (1.0f - sa)) * invOutA), 0l, 255l));
        rgba[idx + 2] = static_cast<uint8_t>(std::clamp(std::lround((sb * sa + db * da * (1.0f - sa)) * invOutA), 0l, 255l));
        rgba[idx + 3] = static_cast<uint8_t>(std::clamp(std::lround(outA * 255.0f), 0l, 255l));
    };

    // 1. Back lighter-amber folder plate + short angled Win11-style tab (x: 2..510, y: 2..510).
    constexpr float kThumbTop = 48.0f;
    constexpr float kFlapTop = 424.0f;
    for (int y = 0; y < dim; y++) {
        const float py = (static_cast<float>(y) + 0.5f) / scale;
        for (int x = 0; x < dim; x++) {
            const float px = (static_cast<float>(x) + 0.5f) / scale;

            // Short tab (y: 2..50) with a clean ~45-degree angled right edge from (186, 2) to (220, 36).
            const float dTabBox = sdRoundBox(px, py, 130.0f, 30.0f, 128.0f, 28.0f, 12.0f);
            const float dTabSlope = ((px - 186.0f) - (py - 2.0f)) * 0.70710678f;
            const float dTab = smaxf(dTabBox, dTabSlope, 8.0f);
            const float dBody = sdRoundBox(px, py, 256.0f, 273.0f, 254.0f, 237.0f, 12.0f);
            const float dBack = sminf(dTab, dBody, 6.0f);

            const float backMask = 1.0f - smoothstepf(-0.75f, 0.75f, dBack);
            if (backMask > 0.0f) {
                const float tGrad = std::clamp(py / 512.0f, 0.0f, 1.0f);
                // Lighter Win11-matched warm amber for the tab & top lip.
                float br = 247.0f * (1.0f - tGrad) + 230.0f * tGrad;
                float bg = 198.0f * (1.0f - tGrad) + 172.0f * tGrad;
                float bb = 72.0f * (1.0f - tGrad) + 46.0f * tGrad;
                // Dark background inside the thumbnail well so 4px gutters between thumbs stay crisp.
                if (py >= kThumbTop && py <= kFlapTop) {
                    br = 20.0f;
                    bg = 22.0f;
                    bb = 28.0f;
                } else if (dBack > -2.5f && py < 44.0f) {
                    const float hi = (1.0f - smoothstepf(-2.5f, 0.0f, dBack)) * 0.30f;
                    br = std::min(255.0f, br + 20.0f * hi);
                    bg = std::min(255.0f, bg + 28.0f * hi);
                    bb = std::min(255.0f, bb + 44.0f * hi);
                }
                blendOver(x, y, br, bg, bb, backMask);
            }
        }
    }

    // 2. Full-width sharp-cornered (no rounding, no side amber) mini-thumbnails (x: 2..510, y: 48..426).
    struct CellRect {
        float x0, y0, w, h;
    };
    const size_t count = std::min<size_t>(thumbs.size(), 4u);
    std::vector<CellRect> cells;
    // Content region: x = 2..510 (508px wide), y = 48..426 (378px tall), 4px clean gutters.
    if (count == 1) {
        cells = {{2.0f, 48.0f, 508.0f, 378.0f}};
    } else if (count == 2) {
        cells = {
            {2.0f, 48.0f, 252.0f, 378.0f},
            {258.0f, 48.0f, 252.0f, 378.0f},
        };
    } else if (count == 3) {
        cells = {
            {2.0f, 48.0f, 256.0f, 378.0f},
            {262.0f, 48.0f, 248.0f, 187.0f},
            {262.0f, 239.0f, 248.0f, 187.0f},
        };
    } else {
        cells = {
            {2.0f, 48.0f, 252.0f, 187.0f},
            {258.0f, 48.0f, 252.0f, 187.0f},
            {2.0f, 239.0f, 252.0f, 187.0f},
            {258.0f, 239.0f, 252.0f, 187.0f},
        };
    }

    for (size_t i = 0; i < count; i++) {
        const CellRect& c = cells[i];
        const int px0 = std::clamp(static_cast<int>(std::lround(c.x0 * scale)), 0, dim - 1);
        const int py0 = std::clamp(static_cast<int>(std::lround(c.y0 * scale)), 0, dim - 1);
        const int px1 = std::clamp(static_cast<int>(std::lround((c.x0 + c.w) * scale)), px0 + 1, dim);
        const int py1 = std::clamp(static_cast<int>(std::lround((c.y0 + c.h) * scale)), py0 + 1, dim);
        const int dstW = px1 - px0;
        const int dstH = py1 - py0;

        const std::vector<uint8_t> tileRgba = coverCropResizeRgba(
                thumbs[i].rgba.data(), thumbs[i].width, thumbs[i].height, dstW, dstH);
        if (tileRgba.empty()) continue;

        for (int y = py0; y < py1; y++) {
            const int ty = y - py0;
            const size_t tRow = static_cast<size_t>(ty) * static_cast<size_t>(dstW) * 4u;
            for (int x = px0; x < px1; x++) {
                const int tx = x - px0;
                const size_t tIdx = tRow + static_cast<size_t>(tx) * 4u;
                const float ta = static_cast<float>(tileRgba[tIdx + 3]) * (1.0f / 255.0f);
                const float tr = static_cast<float>(tileRgba[tIdx + 0]) * ta + 20.0f * (1.0f - ta);
                const float tg = static_cast<float>(tileRgba[tIdx + 1]) * ta + 22.0f * (1.0f - ta);
                const float tb = static_cast<float>(tileRgba[tIdx + 2]) * ta + 28.0f * (1.0f - ta);
                const size_t oIdx = (static_cast<size_t>(y) * static_cast<size_t>(dim) + static_cast<size_t>(x)) * 4u;
                rgba[oIdx + 0] = static_cast<uint8_t>(std::clamp(std::lround(tr), 0l, 255l));
                rgba[oIdx + 1] = static_cast<uint8_t>(std::clamp(std::lround(tg), 0l, 255l));
                rgba[oIdx + 2] = static_cast<uint8_t>(std::clamp(std::lround(tb), 0l, 255l));
                rgba[oIdx + 3] = 255;
            }
        }
    }

    // 3. Lighter sunny Win11 amber bottom front folder flap sized for the folder title.
    const int flapShadowY0 = std::max(0, static_cast<int>(std::floor((kFlapTop - 14.0f) * scale)));
    for (int y = flapShadowY0; y < dim; y++) {
        const float py = (static_cast<float>(y) + 0.5f) / scale;
        for (int x = 0; x < dim; x++) {
            const float px = (static_cast<float>(x) + 0.5f) / scale;

            // Soft upward drop shadow cast by the front flap onto the bottom of the thumbnails.
            if (py < kFlapTop && px >= 2.0f && px <= 510.0f) {
                const float dist = kFlapTop - py;
                if (dist < 14.0f) {
                    const float sh = (1.0f - smoothstepf(0.0f, 14.0f, dist)) * 0.34f;
                    blendOver(x, y, 0.0f, 0.0f, 0.0f, sh);
                }
                continue;
            }

            // Front bottom flap clipped cleanly to the folder's outer rounded bottom contour.
            const float dOuter = sdRoundBox(px, py, 256.0f, 273.0f, 254.0f, 237.0f, 12.0f);
            const float dTopLip = kFlapTop - py;
            const float dFlap = std::max(dOuter, dTopLip);
            const float flapMask = 1.0f - smoothstepf(-0.75f, 0.75f, dFlap);
            if (flapMask > 0.0f) {
                const float tGrad = std::clamp((py - kFlapTop) / (510.0f - kFlapTop), 0.0f, 1.0f);
                // Slightly lighter sunny Win11 folder amber (#ffe074 -> #f6c445).
                float fr = 255.0f * (1.0f - tGrad) + 246.0f * tGrad;
                float fg = 224.0f * (1.0f - tGrad) + 196.0f * tGrad;
                float fb = 116.0f * (1.0f - tGrad) + 69.0f * tGrad;

                // Crisp bright catchlight along the top lip of the bottom flap.
                if (py >= kFlapTop && py < kFlapTop + 3.0f) {
                    const float hi = (1.0f - smoothstepf(0.0f, 3.0f, py - kFlapTop)) * 0.50f;
                    fr = std::min(255.0f, fr + 12.0f * hi);
                    fg = std::min(255.0f, fg + 24.0f * hi);
                    fb = std::min(255.0f, fb + 60.0f * hi);
                }
                blendOver(x, y, fr, fg, fb, flapMask);
            }
        }
    }

    return rgba;
}

// Forward declarations for shared media extraction helpers used by both providers
// and collectFolderMiniThumbs().
std::vector<uint8_t> renderAudioFourierWaveformRgba(const media::AudioPcmData& pcm, int dim);

struct ThumbRequestCtx {
    std::filesystem::path sourcePath;
    bool isDirectory = false;
    bool useMoviePosters = false;
    bool allowOnlineMediaArt = true;
    file_utils::MediaKind mediaKind = file_utils::MediaKind::Unknown;
    const std::function<bool()>* isCancelled = nullptr;

    static ThumbRequestCtx make(
            const std::filesystem::path& path,
            const std::function<bool()>* cancelFn = nullptr,
            const bool useMoviePosters = false,
            const bool allowOnlineMediaArt = true) {
        ThumbRequestCtx ctx;
        ctx.sourcePath = path;
        ctx.useMoviePosters = useMoviePosters;
        ctx.allowOnlineMediaArt = allowOnlineMediaArt;
        std::error_code ec;
        ctx.isDirectory = std::filesystem::is_directory(path, ec) && !ec;
        if (!ctx.isDirectory) {
            ctx.mediaKind = file_utils::classifyPath(path);
        }
        ctx.isCancelled = cancelFn;
        return ctx;
    }

    bool cancelled() const {
        return isCancelled != nullptr && *isCancelled && (*isCancelled)();
    }

    std::function<bool()> cancelCallback() const {
        return (isCancelled != nullptr) ? *isCancelled : std::function<bool()>{};
    }
};

struct ThumbGenerationResult {
    int width = 0;
    int height = 0;
    bool isFullFrameThumb = false;
    bool fromMediaArt = false;
    bool isMoviePoster = false;
    bool freshlyGenerated = false;
};

bool loadCachedThumbRgba(
        const std::filesystem::path& sourcePath,
        const std::filesystem::path& cachedPath,
        int& outW,
        int& outH,
        std::vector<uint8_t>& outRgba) {
    if (!ThumbGenerator::isThumbCacheFresh(cachedPath, sourcePath)) return false;
    LoadedImage cached = decodeImageFile(cachedPath);
    if (cached.pixels == nullptr ||
        cached.width <= 0 || cached.height <= 0 ||
        cached.width > ThumbGenerator::MAX_THUMB_DIM ||
        cached.height > ThumbGenerator::MAX_THUMB_DIM) {
        return false;
    }
    const size_t bytes = static_cast<size_t>(cached.width) * static_cast<size_t>(cached.height) * 4u;
    outRgba.resize(bytes);
    std::memcpy(outRgba.data(), cached.pixels, bytes);
    outW = cached.width;
    outH = cached.height;
    return true;
}

bool loadCachedThumbForProvider(
        const ThumbRequestCtx& ctx,
        const std::filesystem::path& cachedPath,
        const bool fullFrame,
        ThumbGenerationResult& result,
        std::vector<uint8_t>& rgba) {
    if (!loadCachedThumbRgba(ctx.sourcePath, cachedPath, result.width, result.height, rgba)) {
        return false;
    }
    result.isFullFrameThumb = fullFrame;
    return true;
}

bool applyRgbaBitmap(
        platform::RgbaBitmap& bmp,
        const bool isDir,
        ThumbGenerationResult& result,
        std::vector<uint8_t>& rgba,
        const bool forceFullFrame = false) {
    if (bmp.width <= 0 || bmp.height <= 0 || bmp.rgba.empty()) return false;
    int dstW = bmp.width;
    int dstH = bmp.height;
    if (dstW > ThumbGenerator::MAX_THUMB_DIM || dstH > ThumbGenerator::MAX_THUMB_DIM) {
        const double scale = std::min(
                static_cast<double>(ThumbGenerator::MAX_THUMB_DIM) / static_cast<double>(dstW),
                static_cast<double>(ThumbGenerator::MAX_THUMB_DIM) / static_cast<double>(dstH));
        dstW = std::clamp(static_cast<int>(std::lround(dstW * scale)), 1, ThumbGenerator::MAX_THUMB_DIM);
        dstH = std::clamp(static_cast<int>(std::lround(dstH * scale)), 1, ThumbGenerator::MAX_THUMB_DIM);
        rgba = resizeRgbaSrgb(bmp.rgba.data(), bmp.width, bmp.height, dstW, dstH);
    } else {
        rgba = std::move(bmp.rgba);
    }
    if (rgba.empty()) return false;
    result.width = dstW;
    result.height = dstH;
    result.isFullFrameThumb = forceFullFrame ||
            (!isDir && bmp.isThumbnail && isOpaqueFullFrameThumbnail(rgba.data(), dstW, dstH));
    return true;
}

bool applyFileTypeIconFallback(
        const ThumbRequestCtx& ctx,
        ThumbGenerationResult& result,
        std::vector<uint8_t>& rgba) {
    if (ctx.cancelled()) return false;
    platform::PathIconResult iconRes = platform::extractPathIconRgba(
            ctx.sourcePath, ctx.isDirectory, ThumbGenerator::MAX_THUMB_DIM);
    return applyRgbaBitmap(iconRes.bitmap, ctx.isDirectory, result, rgba);
}

bool decodeAndFitImageRgba(
        const std::filesystem::path& imagePath,
        const int maxDim,
        const std::function<bool()>& isCancelled,
        int& outW,
        int& outH,
        std::vector<uint8_t>& outRgba) {
    if (isCancelled && isCancelled()) return false;
    LoadedImage source = decodeImageFile(imagePath);
    if (source.pixels == nullptr || source.width <= 0 || source.height <= 0) {
        return false;
    }
    if (isCancelled && isCancelled()) return false;

    int dstW = source.width;
    int dstH = source.height;
    if (maxDim > 0 && (source.width > maxDim || source.height > maxDim)) {
        const double scale = std::min(
                static_cast<double>(maxDim) / static_cast<double>(source.width),
                static_cast<double>(maxDim) / static_cast<double>(source.height));
        dstW = std::clamp(static_cast<int>(std::lround(source.width * scale)), 1, maxDim);
        dstH = std::clamp(static_cast<int>(std::lround(source.height * scale)), 1, maxDim);
        outRgba = resizeRgbaSrgb(source.pixels, source.width, source.height, dstW, dstH);
    } else {
        const size_t bytes = static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u;
        outRgba.resize(bytes);
        std::memcpy(outRgba.data(), source.pixels, bytes);
    }
    if (outRgba.empty()) return false;
    outW = dstW;
    outH = dstH;
    return true;
}

struct VideoPreviewOutcome {
    platform::RgbaBitmap bitmap;
    bool fromLibav = false;
};

VideoPreviewOutcome extractVideoPreviewBitmap(
        const std::filesystem::path& vidPath,
        const int shellDim,
        const int shellTimeoutMs,
        const int libavTimeoutMs,
        const std::function<bool()>& isCancelled) {
    VideoPreviewOutcome out;
    auto cancelled = [&]() -> bool { return isCancelled && isCancelled(); };
    if (cancelled()) return out;

    // Use CacheOnly so uncached videos never stall on the single Shell STA thread.
    platform::ShellThumbResult shellRes = platform::extractFileThumbnailRgbaEx(
            vidPath,
            shellDim,
            platform::ShellThumbMode::CacheOnly,
            shellTimeoutMs,
            isCancelled);
    if (cancelled()) return out;
    if (!shellRes.timedOut && shellRes.bitmap.isThumbnail &&
        !shellRes.bitmap.rgba.empty() && shellRes.bitmap.width > 0 && shellRes.bitmap.height > 0) {
        out.bitmap = std::move(shellRes.bitmap);
        return out;
    }

    platform::RgbaBitmap vidBmp = media::extractVideoThumbnailRgba(
            vidPath, ThumbGenerator::MAX_THUMB_DIM, libavTimeoutMs, isCancelled);
    if (!cancelled() && !vidBmp.rgba.empty() && vidBmp.width > 0 && vidBmp.height > 0) {
        if (vidBmp.width > ThumbGenerator::MAX_THUMB_DIM || vidBmp.height > ThumbGenerator::MAX_THUMB_DIM) {
            const double scale = std::min(
                    static_cast<double>(ThumbGenerator::MAX_THUMB_DIM) / static_cast<double>(vidBmp.width),
                    static_cast<double>(ThumbGenerator::MAX_THUMB_DIM) / static_cast<double>(vidBmp.height));
            const int dstW = std::clamp(
                    static_cast<int>(std::lround(vidBmp.width * scale)), 1, ThumbGenerator::MAX_THUMB_DIM);
            const int dstH = std::clamp(
                    static_cast<int>(std::lround(vidBmp.height * scale)), 1, ThumbGenerator::MAX_THUMB_DIM);
            std::vector<uint8_t> resized = resizeRgbaSrgb(
                    vidBmp.rgba.data(), vidBmp.width, vidBmp.height, dstW, dstH);
            if (!resized.empty()) {
                vidBmp.width = dstW;
                vidBmp.height = dstH;
                vidBmp.rgba = std::move(resized);
            }
        }
        if (!cancelled() && vidBmp.width <= ThumbGenerator::MAX_THUMB_DIM &&
            vidBmp.height <= ThumbGenerator::MAX_THUMB_DIM) {
            const std::filesystem::path vidCache = ThumbGenerator::cachePathFor(vidPath);
            writePngFileAtomic(vidCache, vidBmp.rgba.data(), vidBmp.width, vidBmp.height,
                    file_utils::readFileStamp(vidPath));
        }
        out.bitmap = std::move(vidBmp);
        out.fromLibav = true;
    }
    return out;
}

platform::RgbaBitmap renderPdfPreviewBitmap(
        const std::filesystem::path& pdfPath,
        const int maxDim,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    if (isCancelled && isCancelled()) return {};
    platform::RgbaBitmap pdfBmp = platform::renderPdfFirstPageRgba(pdfPath, maxDim, timeoutMs, isCancelled);
    if ((isCancelled && isCancelled()) || pdfBmp.rgba.empty() || pdfBmp.width <= 0 || pdfBmp.height <= 0) {
        return {};
    }
    return pdfBmp;
}

std::vector<uint8_t> generateAudioWaveformRgba(
        const std::filesystem::path& audioPath,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    auto cancelled = [&]() -> bool { return isCancelled && isCancelled(); };
    if (cancelled()) return {};

    const media::AudioPcmData pcm = media::extractAudioPcm(
            audioPath, /*maxSeconds=*/3.0, /*targetSampleRate=*/16000, timeoutMs, isCancelled);
    if (cancelled() || pcm.samples.empty()) return {};

    std::vector<uint8_t> waveRgba = renderAudioFourierWaveformRgba(pcm, ThumbGenerator::MAX_THUMB_DIM);
    if (!waveRgba.empty() && !cancelled()) {
        writePngFileAtomic(
                ThumbGenerator::cachePathFor(audioPath),
                waveRgba.data(),
                ThumbGenerator::MAX_THUMB_DIM,
                ThumbGenerator::MAX_THUMB_DIM,
                file_utils::readFileStamp(audioPath));
    }
    return waveRgba;
}

std::vector<MiniThumb> collectFolderMiniThumbs(
        const std::filesystem::path& folderPath,
        const bool useMoviePosters,
        const bool allowOnlineMediaArt,
        const std::function<bool()>& isCancelled) {
    constexpr size_t kMaxThumbs = 4;
    constexpr size_t kMaxTopEntries = 128;
    constexpr size_t kMaxSubdirEntries = 48;
    constexpr size_t kMaxSubdirsVisited = 24;
    constexpr int kMaxDepth = 4;
    constexpr uint64_t kMaxChildImageBytes = 25ull * 1024ull * 1024ull;

    std::vector<MiniThumb> out;
    out.reserve(kMaxThumbs);

    auto cancelled = [&]() -> bool {
        return isCancelled && isCancelled();
    };

    const MediaArtMode artMode = useMoviePosters
            ? MediaArtMode::MoviePoster
            : MediaArtMode::LandscapeCard;

    auto tryLoadCached = [&](const std::filesystem::path& p, const file_utils::MediaKind kind) -> bool {
        // For video files, first reuse already-downloaded/extracted media art (episode stills,
        // movie scenes, posters) directly from ~/.epsydo/media/ — zero network, zero decoding.
        if (kind == file_utils::MediaKind::Video && allowOnlineMediaArt) {
            platform::RgbaBitmap art = media_art::tryLoadCachedMediaArtForFolderPreview(
                    p, artMode, ThumbGenerator::MAX_THUMB_DIM);
            if (!art.rgba.empty() && art.width > 0 && art.height > 0) {
                out.push_back({art.width, art.height, std::move(art.rgba)});
                return true;
            }
        }
        MiniThumb mt;
        if (!loadCachedThumbRgba(p, ThumbGenerator::cachePathFor(p), mt.width, mt.height, mt.rgba)) {
            return false;
        }
        out.push_back(std::move(mt));
        return true;
    };

    std::vector<std::filesystem::path> uncachedImages;
    std::vector<std::filesystem::path> uncachedVideos;
    std::vector<std::filesystem::path> uncachedPdfs;
    std::vector<std::filesystem::path> uncachedAudios;

    // Bounded BFS up to depth 4 (max 24 subfolders) so nested media folders (e.g. Vixen/..., TV/Show/...)
    // find their images/videos/PDFs/audio quickly without ever walking huge trees.
    struct DirQueueItem {
        std::filesystem::path path;
        int depth = 0;
    };
    std::vector<DirQueueItem> dirQueue;
    dirQueue.reserve(kMaxSubdirsVisited + 1u);
    dirQueue.push_back({folderPath, 0});

    size_t subdirsQueued = 0;
    for (size_t qIdx = 0; qIdx < dirQueue.size() && out.size() < kMaxThumbs; qIdx++) {
        if (cancelled()) return out;
        const std::filesystem::path curDir = dirQueue[qIdx].path;
        const int curDepth = dirQueue[qIdx].depth;
        const size_t maxEntries = (curDepth == 0) ? kMaxTopEntries : kMaxSubdirEntries;

        std::error_code ec;
        std::filesystem::directory_iterator it(
                curDir, std::filesystem::directory_options::skip_permission_denied, ec);
        const std::filesystem::directory_iterator end;
        size_t visited = 0;
        while (!ec && it != end && visited < maxEntries && out.size() < kMaxThumbs) {
            if (cancelled()) return out;
            visited++;
            const std::filesystem::path p = it->path();
            std::error_code typeEc;
            const bool isSubdir = it->is_directory(typeEc) && !typeEc;
            if (isSubdir) {
                if (curDepth < kMaxDepth &&
                    subdirsQueued < kMaxSubdirsVisited &&
                    !platform::isHiddenDirectory(p)) {
                    dirQueue.push_back({p, curDepth + 1});
                    subdirsQueued++;
                }
            } else if (!platform::isHiddenFile(p)) {
                const file_utils::MediaKind kind = file_utils::classifyPath(p);
                if (kind == file_utils::MediaKind::Image ||
                    kind == file_utils::MediaKind::Video ||
                    kind == file_utils::MediaKind::Pdf ||
                    kind == file_utils::MediaKind::Audio) {
                    // Pass 1 (instant): prefer already-cached media art and thumbnails first!
                    if (tryLoadCached(p, kind)) {
                        it.increment(ec);
                        continue;
                    }
                    switch (kind) {
                        case file_utils::MediaKind::Image:
                            if (uncachedImages.size() < kMaxThumbs * 2u) {
                                const uint64_t sz = safeFileSize(p);
                                if (sz > 0 && sz <= kMaxChildImageBytes) {
                                    uncachedImages.push_back(p);
                                }
                            }
                            break;
                        case file_utils::MediaKind::Video:
                            if (uncachedVideos.size() < kMaxThumbs) {
                                uncachedVideos.push_back(p);
                            }
                            break;
                        case file_utils::MediaKind::Pdf:
                            if (uncachedPdfs.size() < kMaxThumbs) {
                                uncachedPdfs.push_back(p);
                            }
                            break;
                        case file_utils::MediaKind::Audio:
                            if (uncachedAudios.size() < kMaxThumbs) {
                                uncachedAudios.push_back(p);
                            }
                            break;
                        case file_utils::MediaKind::Unknown:
                            break;
                    }
                }
            }
            it.increment(ec);
        }

        // Stop exploring deeper subfolders once we already have enough fast image candidates at shallow depth.
        if (out.size() + uncachedImages.size() >= kMaxThumbs) {
            break;
        }
    }
    if (cancelled() || out.size() >= kMaxThumbs) return out;

    // Pass 2: decode uncached supported images.
    for (const auto& imgPath : uncachedImages) {
        if (cancelled() || out.size() >= kMaxThumbs) break;
        MiniThumb mt;
        if (decodeAndFitImageRgba(
                imgPath, ThumbGenerator::MAX_THUMB_DIM, isCancelled, mt.width, mt.height, mt.rgba)) {
            out.push_back(std::move(mt));
        }
    }
    if (cancelled() || out.size() >= kMaxThumbs) return out;

    // Pass 3: uncached videos — use smart non-black scene sampling (skipping 0-1s black fades/intros)
    // and persist to .thumb512.png so opening the folder later reuses the same frame immediately.
    for (const auto& vidPath : uncachedVideos) {
        if (cancelled() || out.size() >= kMaxThumbs) break;
        platform::RgbaBitmap scene = media::extractBestVideoSceneRgba(
                vidPath, ThumbGenerator::MAX_THUMB_DIM, /*timeoutMs=*/3000, isCancelled);
        if (!cancelled() && !scene.rgba.empty() && scene.width > 0 && scene.height > 0) {
            writePngFileAtomic(ThumbGenerator::cachePathFor(vidPath),
                    scene.rgba.data(), scene.width, scene.height,
                    file_utils::readFileStamp(vidPath));
            out.push_back({scene.width, scene.height, std::move(scene.rgba)});
            continue;
        }
        VideoPreviewOutcome preview = extractVideoPreviewBitmap(
                vidPath, /*shellDim=*/256, /*shellTimeoutMs=*/500, /*libavTimeoutMs=*/3500, isCancelled);
        if (!preview.bitmap.rgba.empty() && preview.bitmap.width > 0 && preview.bitmap.height > 0) {
            out.push_back({preview.bitmap.width, preview.bitmap.height, std::move(preview.bitmap.rgba)});
        }
    }
    if (cancelled() || out.size() >= kMaxThumbs) return out;

    // Pass 4: PDFs (native page-1 render).
    for (const auto& pdfPath : uncachedPdfs) {
        if (cancelled() || out.size() >= kMaxThumbs) break;
        platform::RgbaBitmap pdfBmp = renderPdfPreviewBitmap(pdfPath, 256, 4000, isCancelled);
        if (!pdfBmp.rgba.empty() && pdfBmp.width > 0 && pdfBmp.height > 0) {
            out.push_back({pdfBmp.width, pdfBmp.height, std::move(pdfBmp.rgba)});
        }
    }
    if (cancelled() || out.size() >= kMaxThumbs) return out;

    // Pass 5: Audio files (2s Fourier sine-wave waveform + disk cache).
    for (const auto& audPath : uncachedAudios) {
        if (cancelled() || out.size() >= kMaxThumbs) break;
        std::vector<uint8_t> waveRgba = generateAudioWaveformRgba(audPath, /*timeoutMs=*/4000, isCancelled);
        if (!waveRgba.empty()) {
            out.push_back({ThumbGenerator::MAX_THUMB_DIM, ThumbGenerator::MAX_THUMB_DIM, std::move(waveRgba)});
        }
    }

    return out;
}

// Extracts constituent sine waves from 2 seconds of audio via FFT decomposition and renders
// each extracted sine wave as a distinct, layered glowing curved line (1..16 discrete channels).
std::vector<uint8_t> renderAudioFourierWaveformRgba(const media::AudioPcmData& pcm, const int dim) {
    if (pcm.sampleRate <= 0 || pcm.channels <= 0 || pcm.samples.empty() || dim < 64) {
        return {};
    }

    const int channels = std::clamp(pcm.channels, 1, audio_vis::kMaxChannels);
    const size_t totalFrames = pcm.samples.size() / static_cast<size_t>(channels);
    if (totalFrames < 64) return {};

    // Pick a 2-second slice, skipping dead leading silence if the track is longer than 2 seconds.
    const size_t targetWindowFrames = static_cast<size_t>(pcm.sampleRate) * 2u;
    const size_t windowFrames = std::min(totalFrames, targetWindowFrames);
    size_t startFrame = 0;
    if (totalFrames > windowFrames) {
        const size_t maxStart = totalFrames - windowFrames;
        const size_t hop = std::max<size_t>(1u, static_cast<size_t>(pcm.sampleRate) / 4u);
        for (size_t pos = 0; pos <= maxStart; pos += hop) {
            const size_t end = std::min(totalFrames, pos + hop);
            double sumSq = 0.0;
            size_t count = 0;
            for (size_t f = pos; f < end; f += 4u) {
                for (int c = 0; c < channels; c++) {
                    const float s = pcm.samples[f * static_cast<size_t>(channels) + static_cast<size_t>(c)];
                    sumSq += static_cast<double>(s) * static_cast<double>(s);
                    count++;
                }
            }
            if (count > 0 && std::sqrt(sumSq / static_cast<double>(count)) > 0.012) {
                startFrame = pos;
                break;
            }
        }
    }

    constexpr size_t kFftSize = audio_vis::kFftSize;
    constexpr size_t kHalfFft = audio_vis::kHalfFft;
    constexpr size_t kNumSlices = audio_vis::kEnvSlices;

    const auto bands = audio_vis::frequencyBandsForChannels(channels, /*liveProfile=*/false);
    const size_t numBands = bands.size();
    const float binHz = static_cast<float>(pcm.sampleRate) / static_cast<float>(kFftSize);

    struct ExtractedSine {
        int channel = 0;
        size_t bandIdx = 0;
        float freqHz = 220.0f;
        float amplitude = 0.5f;
        float phase = 0.0f;
        std::vector<float> env;
    };

    audio_vis::AudioWaveformRenderer renderer(dim);
    std::vector<ExtractedSine> sines;
    sines.reserve(static_cast<size_t>(channels) * numBands);

    std::vector<float> sliceBuf(kFftSize, 0.0f);
    std::vector<float> sliceMag(kHalfFft, 0.0f);

    for (int ch = 0; ch < channels; ch++) {
        std::vector<float> avgMag(kHalfFft, 0.0f);
        std::vector<float> bestSliceMag(kHalfFft, 0.0f);
        std::vector<float> bestSlicePhase(kHalfFft, 0.0f);
        std::vector<std::vector<float>> bandEnv(numBands, std::vector<float>(kNumSlices, 0.0f));

        for (size_t s = 0; s < kNumSlices; s++) {
            const double frac = (kNumSlices > 1)
                    ? (static_cast<double>(s) / static_cast<double>(kNumSlices - 1))
                    : 0.0;
            const size_t center = startFrame + static_cast<size_t>(frac * static_cast<double>(windowFrames - 1));
            const int64_t winStart = static_cast<int64_t>(center) - static_cast<int64_t>(kFftSize / 2);

            for (size_t i = 0; i < kFftSize; i++) {
                const int64_t idx = winStart + static_cast<int64_t>(i);
                sliceBuf[i] = (idx >= 0 && static_cast<size_t>(idx) < totalFrames)
                        ? pcm.samples[static_cast<size_t>(idx) * static_cast<size_t>(channels) + static_cast<size_t>(ch)]
                        : 0.0f;
            }

            renderer.runWindowedFft(sliceBuf.data(), kFftSize);
            const auto& re = renderer.fftRe();
            const auto& im = renderer.fftIm();

            const float invScale = 1.0f / static_cast<float>(kHalfFft);
            for (size_t k = 1; k < kHalfFft; k++) {
                const float m = std::hypot(re[k], im[k]) * invScale;
                sliceMag[k] = m;
                avgMag[k] += m;
                if (m > bestSliceMag[k]) {
                    bestSliceMag[k] = m;
                    bestSlicePhase[k] = std::atan2(im[k], re[k]);
                }
            }

            for (size_t b = 0; b < numBands; b++) {
                const auto [k0, k1] = audio_vis::bandBinRange(bands[b], binHz, kHalfFft);
                float peakM = 0.0f;
                for (size_t k = k0; k <= k1; k++) {
                    if (sliceMag[k] > peakM) peakM = sliceMag[k];
                }
                bandEnv[b][s] = std::log1p(peakM * 45.0f);
            }
        }

        // Extract the dominant sine wave peak in each frequency band for this channel.
        for (size_t b = 0; b < numBands; b++) {
            const auto [k0, k1] = audio_vis::bandBinRange(bands[b], binHz, kHalfFft);
            size_t peakBin = k0;
            float peakVal = -1.0f;
            for (size_t k = k0; k <= k1; k++) {
                if (avgMag[k] > peakVal) {
                    peakVal = avgMag[k];
                    peakBin = k;
                }
            }

            // Normalize this band's time envelope to [0..1] with gentle smoothing.
            float envPeak = 0.05f;
            for (float v : bandEnv[b]) envPeak = std::max(envPeak, v);
            for (float& v : bandEnv[b]) v = std::clamp(v / envPeak, 0.0f, 1.0f);
            std::vector<float> smoothEnv(kNumSlices);
            smoothEnv[0] = 0.7f * bandEnv[b][0] + 0.3f * bandEnv[b][1];
            for (size_t s = 1; s + 1 < kNumSlices; s++) {
                smoothEnv[s] = 0.25f * bandEnv[b][s - 1] + 0.50f * bandEnv[b][s] + 0.25f * bandEnv[b][s + 1];
            }
            smoothEnv.back() = 0.3f * bandEnv[b][kNumSlices - 2] + 0.7f * bandEnv[b].back();

            ExtractedSine sine;
            sine.channel = ch;
            sine.bandIdx = b;
            sine.freqHz = std::max(30.0f, static_cast<float>(peakBin) * binHz);
            sine.amplitude = std::log1p((peakVal / static_cast<float>(kNumSlices)) * 60.0f);
            sine.phase = bestSlicePhase[peakBin];
            sine.env = std::move(smoothEnv);
            sines.push_back(std::move(sine));
        }
    }

    // Normalize extracted sine amplitudes across all waves so the strongest tones stand tallest
    // while fainter harmonics remain clearly visible.
    float maxAmpVal = 0.05f;
    for (const auto& s : sines) maxAmpVal = std::max(maxAmpVal, s.amplitude);
    for (auto& s : sines) {
        const float norm = std::clamp(s.amplitude / maxAmpVal, 0.0f, 1.0f);
        s.amplitude = 0.22f + 0.78f * std::sqrt(norm);
    }

    renderer.beginFrame(dim);
    const float densityScale = std::clamp(8.0f / static_cast<float>(std::max<size_t>(8u, sines.size())), 0.52f, 1.0f);
    for (const ExtractedSine& s : sines) {
        audio_vis::AudioWaveformRenderer::WaveDesc desc;
        desc.channels = channels;
        desc.channel = s.channel;
        desc.bandIdx = s.bandIdx;
        desc.numBands = numBands;
        desc.freqHz = s.freqHz;
        desc.phase = s.phase;
        desc.constAmp = 0.52f * s.amplitude;
        desc.envAmp = 0.48f * s.amplitude;
        desc.env = s.env.data();
        desc.envCount = s.env.size();
        desc.intensity = (0.62f + 0.38f * s.amplitude) * (0.72f + 0.28f * densityScale);
        desc.densityScale = densityScale;
        desc.cyclesSlope = 11.5f;
        desc.highFreqAtten = 0.22f;
        desc.multiChBandOffsetScale = 0.007f;
        renderer.drawWave(desc);
    }

    std::vector<uint8_t> rgba;
    renderer.compositeToRgba(rgba);
    return rgba;
}

// --- Polymorphic Thumbnail Provider Strategy Hierarchy ---
class IThumbProvider {
public:
    virtual ~IThumbProvider() = default;
    virtual bool matches(const ThumbRequestCtx& ctx) const = 0;
    virtual bool isHeavy(const ThumbRequestCtx& ctx) const = 0;
    virtual bool generate(
            const ThumbRequestCtx& ctx,
            ThumbGenerationResult& result,
            std::vector<uint8_t>& rgba) const = 0;
};

class FolderThumbProvider final : public IThumbProvider {
public:
    bool matches(const ThumbRequestCtx& ctx) const override {
        return ctx.isDirectory;
    }

    bool isHeavy(const ThumbRequestCtx& ctx) const override {
        // Cached folder collages load in <1ms on the fast lane; uncached folders build their
        // mini-thumbnail collage on the heavy lane so app launch stays instant.
        return !ThumbGenerator::isThumbCacheFresh(
                ThumbGenerator::cachePathFor(ctx.sourcePath), ctx.sourcePath);
    }

    bool generate(
            const ThumbRequestCtx& ctx,
            ThumbGenerationResult& result,
            std::vector<uint8_t>& rgba) const override {
        const std::filesystem::path folderThumbPath = ThumbGenerator::cachePathFor(ctx.sourcePath);
        if (loadCachedThumbForProvider(ctx, folderThumbPath, /*fullFrame=*/false, result, rgba)) {
            return true;
        }
        if (ctx.cancelled()) return false;

        const std::function<bool()> cancelCb = ctx.cancelCallback();
        const std::vector<MiniThumb> minis = collectFolderMiniThumbs(
                ctx.sourcePath, ctx.useMoviePosters, ctx.allowOnlineMediaArt, cancelCb);
        if (ctx.cancelled()) return false;
        if (!minis.empty()) {
            std::vector<uint8_t> collageRgba = renderFolderCollageRgba(minis, ThumbGenerator::MAX_THUMB_DIM);
            if (!collageRgba.empty()) {
                result.width = ThumbGenerator::MAX_THUMB_DIM;
                result.height = ThumbGenerator::MAX_THUMB_DIM;
                result.isFullFrameThumb = false;
                rgba = std::move(collageRgba);
                if (!ctx.cancelled()) {
                    writePngFileAtomic(folderThumbPath, rgba.data(), result.width, result.height);
                }
                return true;
            }
        }

        // Folders with no media collage should always use the full-size Shell folder icon (preserving
        // custom special-folder icons) rather than Windows' SIIGBF_THUMBNAILONLY, which embeds a tiny
        // icon inside a 512x512 transparent canvas for folders that only contain empty subfolders.
        platform::ShellThumbResult shellRes = platform::extractFileThumbnailRgbaEx(
                ctx.sourcePath,
                ThumbGenerator::MAX_THUMB_DIM,
                platform::ShellThumbMode::IconOnly,
                ThumbGenerator::SHELL_TIMEOUT_MS,
                cancelCb);
        if (ctx.cancelled()) return false;
        if (!shellRes.timedOut && applyRgbaBitmap(shellRes.bitmap, true, result, rgba)) {
            return true;
        }

        result.width = ThumbGenerator::MAX_THUMB_DIM;
        result.height = ThumbGenerator::MAX_THUMB_DIM;
        result.isFullFrameThumb = false;
        rgba = renderFolderTileRgba(ctx.sourcePath, ThumbGenerator::MAX_THUMB_DIM);
        return !rgba.empty();
    }
};

class ImageThumbProvider final : public IThumbProvider {
public:
    bool matches(const ThumbRequestCtx& ctx) const override {
        return !ctx.isDirectory && ctx.mediaKind == file_utils::MediaKind::Image;
    }

    bool isHeavy(const ThumbRequestCtx& ctx) const override {
        if (ThumbGenerator::isThumbCacheFresh(
                ThumbGenerator::cachePathFor(ctx.sourcePath), ctx.sourcePath)) {
            return false;
        }
        return safeFileSize(ctx.sourcePath) > ThumbGenerator::LARGE_IMAGE_THRESHOLD_BYTES;
    }

    bool generate(
            const ThumbRequestCtx& ctx,
            ThumbGenerationResult& result,
            std::vector<uint8_t>& rgba) const override {
        const std::filesystem::path thumbPath = ThumbGenerator::cachePathFor(ctx.sourcePath);
        if (loadCachedThumbForProvider(ctx, thumbPath, /*fullFrame=*/true, result, rgba)) {
            return true;
        }
        if (ctx.cancelled()) return false;

        if (!decodeAndFitImageRgba(
                ctx.sourcePath,
                ThumbGenerator::MAX_THUMB_DIM,
                ctx.cancelCallback(),
                result.width,
                result.height,
                rgba)) {
            return false;
        }
        result.isFullFrameThumb = true;
        result.freshlyGenerated = true;
        if (!ctx.cancelled()) {
            writePngFileAtomic(thumbPath, rgba.data(), result.width, result.height,
                    file_utils::readFileStamp(ctx.sourcePath));
        }
        return true;
    }
};

class PdfThumbProvider final : public IThumbProvider {
public:
    bool matches(const ThumbRequestCtx& ctx) const override {
        return !ctx.isDirectory && ctx.mediaKind == file_utils::MediaKind::Pdf;
    }

    bool isHeavy(const ThumbRequestCtx& ctx) const override {
        if (ThumbGenerator::isThumbCacheFresh(
                ThumbGenerator::cachePathFor(ctx.sourcePath), ctx.sourcePath)) {
            return false;
        }
        return safeFileSize(ctx.sourcePath) > ThumbGenerator::LARGE_PDF_THRESHOLD_BYTES;
    }

    bool generate(
            const ThumbRequestCtx& ctx,
            ThumbGenerationResult& result,
            std::vector<uint8_t>& rgba) const override {
        const std::filesystem::path pdfThumbPath = ThumbGenerator::cachePathFor(ctx.sourcePath);
        if (loadCachedThumbForProvider(ctx, pdfThumbPath, /*fullFrame=*/true, result, rgba)) {
            return true;
        }
        if (ctx.cancelled()) return false;

        const std::function<bool()> cancelCb = ctx.cancelCallback();
        const uint64_t fileSize = safeFileSize(ctx.sourcePath);
        platform::RgbaBitmap fallbackIcon;

        if (fileSize <= ThumbGenerator::LARGE_PDF_THRESHOLD_BYTES) {
            platform::ShellThumbResult shellRes = platform::extractFileThumbnailRgbaEx(
                    ctx.sourcePath,
                    ThumbGenerator::MAX_THUMB_DIM,
                    platform::ShellThumbMode::PreferThumbnail,
                    ThumbGenerator::SHELL_TIMEOUT_MS,
                    cancelCb);
            if (ctx.cancelled()) return false;
            if (!shellRes.timedOut && shellRes.bitmap.isThumbnail &&
                applyRgbaBitmap(shellRes.bitmap, false, result, rgba)) {
                if (result.isFullFrameThumb && !ctx.cancelled()) {
                    writePngFileAtomic(pdfThumbPath, rgba.data(), result.width, result.height,
                            file_utils::readFileStamp(ctx.sourcePath));
                    result.freshlyGenerated = true;
                }
                return true;
            }
            if (!shellRes.timedOut && !shellRes.bitmap.rgba.empty()) {
                fallbackIcon = std::move(shellRes.bitmap);
            }
        }

        if (ctx.cancelled()) return false;

        // Large PDF (>20 MB), or Shell timed out / returned only a generic icon:
        // render page 1 natively with Windows.Data.Pdf and persist to disk cache.
        platform::RgbaBitmap pdfPage = renderPdfPreviewBitmap(
                ctx.sourcePath,
                ThumbGenerator::MAX_THUMB_DIM,
                ThumbGenerator::PDF_RENDER_TIMEOUT_MS,
                cancelCb);
        if (ctx.cancelled()) return false;
        if (applyRgbaBitmap(pdfPage, false, result, rgba, /*forceFullFrame=*/true)) {
            if (!ctx.cancelled()) {
                writePngFileAtomic(pdfThumbPath, rgba.data(), result.width, result.height,
                        file_utils::readFileStamp(ctx.sourcePath));
                result.freshlyGenerated = true;
            }
            return true;
        }

        if (applyRgbaBitmap(fallbackIcon, false, result, rgba)) {
            return true;
        }
        return applyFileTypeIconFallback(ctx, result, rgba);
    }
};

class VideoThumbProvider final : public IThumbProvider {
public:
    bool matches(const ThumbRequestCtx& ctx) const override {
        return !ctx.isDirectory && ctx.mediaKind == file_utils::MediaKind::Video;
    }

    bool isHeavy(const ThumbRequestCtx& ctx) const override {
        return !ThumbGenerator::isThumbCacheFresh(
                ThumbGenerator::cachePathFor(ctx.sourcePath), ctx.sourcePath);
    }

    bool generate(
            const ThumbRequestCtx& ctx,
            ThumbGenerationResult& result,
            std::vector<uint8_t>& rgba) const override {
        const std::filesystem::path videoThumbPath = ThumbGenerator::cachePathFor(ctx.sourcePath);
        const bool hasFreshVideoThumb = ThumbGenerator::isThumbCacheFresh(videoThumbPath, ctx.sourcePath);

        const MediaArtMode artMode = ctx.useMoviePosters
                ? MediaArtMode::MoviePoster
                : MediaArtMode::LandscapeCard;
        bool isPoster = false;
        // Skip FFmpeg embedded-cover-art extraction when a regular .thumb512.png already exists
        // (videos with embedded cover art return early above and never write .thumb512.png).
        platform::RgbaBitmap mediaArt = media_art::tryLoadLocalOrCachedMediaArt(
                ctx.sourcePath, /*isDirectory=*/false, artMode, ThumbGenerator::MAX_THUMB_DIM,
                /*checkEmbeddedCoverArt=*/!hasFreshVideoThumb, ctx.cancelCallback(), &isPoster,
                ctx.allowOnlineMediaArt);
        if (ctx.cancelled()) return false;
        if (applyRgbaBitmap(mediaArt, false, result, rgba, /*forceFullFrame=*/true)) {
            result.fromMediaArt = true;
            result.isMoviePoster = isPoster;
            return true;
        }

        if (loadCachedThumbForProvider(ctx, videoThumbPath, /*fullFrame=*/true, result, rgba)) {
            return true;
        }
        if (ctx.cancelled()) return false;

        VideoPreviewOutcome preview = extractVideoPreviewBitmap(
                ctx.sourcePath,
                ThumbGenerator::MAX_THUMB_DIM,
                ThumbGenerator::SHELL_CACHE_ONLY_TIMEOUT_MS,
                /*libavTimeoutMs=*/6000,
                ctx.cancelCallback());
        if (ctx.cancelled()) return false;
        if (applyRgbaBitmap(preview.bitmap, false, result, rgba, /*forceFullFrame=*/preview.fromLibav)) {
            result.freshlyGenerated = true;
            return true;
        }

        return applyFileTypeIconFallback(ctx, result, rgba);
    }
};

class AudioThumbProvider final : public IThumbProvider {
public:
    bool matches(const ThumbRequestCtx& ctx) const override {
        return !ctx.isDirectory && ctx.mediaKind == file_utils::MediaKind::Audio;
    }

    bool isHeavy(const ThumbRequestCtx& ctx) const override {
        return !ThumbGenerator::isThumbCacheFresh(
                ThumbGenerator::cachePathFor(ctx.sourcePath), ctx.sourcePath);
    }

    bool generate(
            const ThumbRequestCtx& ctx,
            ThumbGenerationResult& result,
            std::vector<uint8_t>& rgba) const override {
        const std::filesystem::path audioThumbPath = ThumbGenerator::cachePathFor(ctx.sourcePath);
        if (loadCachedThumbForProvider(ctx, audioThumbPath, /*fullFrame=*/false, result, rgba)) {
            return true;
        }
        if (ctx.cancelled()) return false;

        std::vector<uint8_t> waveRgba = generateAudioWaveformRgba(
                ctx.sourcePath, /*timeoutMs=*/5000, ctx.cancelCallback());
        if (ctx.cancelled()) return false;
        if (!waveRgba.empty()) {
            result.width = ThumbGenerator::MAX_THUMB_DIM;
            result.height = ThumbGenerator::MAX_THUMB_DIM;
            result.isFullFrameThumb = false;
            result.freshlyGenerated = true;
            rgba = std::move(waveRgba);
            return true;
        }

        return applyFileTypeIconFallback(ctx, result, rgba);
    }
};

class ShellThumbProvider final : public IThumbProvider {
public:
    bool matches(const ThumbRequestCtx& ctx) const override {
        return !ctx.isDirectory;
    }

    bool isHeavy(const ThumbRequestCtx& ctx) const override {
        return safeFileSize(ctx.sourcePath) > ThumbGenerator::LARGE_SHELL_FILE_THRESHOLD_BYTES;
    }

    bool generate(
            const ThumbRequestCtx& ctx,
            ThumbGenerationResult& result,
            std::vector<uint8_t>& rgba) const override {
        const std::function<bool()> cancelCb = ctx.cancelCallback();
        if (safeFileSize(ctx.sourcePath) > ThumbGenerator::LARGE_SHELL_FILE_THRESHOLD_BYTES) {
            // Try already-cached Shell thumbnail first; if absent, allow a bounded Shell call
            // (already isolated on the heavy worker lane) with fast extension-icon fallback.
            platform::ShellThumbResult cachedRes = platform::extractFileThumbnailRgbaEx(
                    ctx.sourcePath,
                    ThumbGenerator::MAX_THUMB_DIM,
                    platform::ShellThumbMode::CacheOnly,
                    ThumbGenerator::SHELL_CACHE_ONLY_TIMEOUT_MS,
                    cancelCb);
            if (ctx.cancelled()) return false;
            if (!cachedRes.timedOut && cachedRes.bitmap.isThumbnail &&
                applyRgbaBitmap(cachedRes.bitmap, false, result, rgba)) {
                return true;
            }
        }

        platform::ShellThumbResult shellRes = platform::extractFileThumbnailRgbaEx(
                ctx.sourcePath,
                ThumbGenerator::MAX_THUMB_DIM,
                platform::ShellThumbMode::PreferThumbnail,
                ThumbGenerator::SHELL_TIMEOUT_MS,
                cancelCb);
        if (ctx.cancelled()) return false;
        if (!shellRes.timedOut && applyRgbaBitmap(shellRes.bitmap, false, result, rgba)) {
            return true;
        }

        // Hung/failed Shell fallback: instant extension-based OS icon without touching file contents.
        return applyFileTypeIconFallback(ctx, result, rgba);
    }
};

// Single ordered provider registry defining the 6-way media type dispatch used by both
// ThumbGenerator::isHeavyJob() and ThumbGenerator::generate().
const std::array<const IThumbProvider*, 6>& thumbProviders() {
    static const FolderThumbProvider kFolderProvider;
    static const ImageThumbProvider kImageProvider;
    static const PdfThumbProvider kPdfProvider;
    static const VideoThumbProvider kVideoProvider;
    static const AudioThumbProvider kAudioProvider;
    static const ShellThumbProvider kShellProvider;
    static const std::array<const IThumbProvider*, 6> kProviders = {
            &kFolderProvider,
            &kImageProvider,
            &kPdfProvider,
            &kVideoProvider,
            &kAudioProvider,
            &kShellProvider,
    };
    return kProviders;
}

const IThumbProvider* resolveThumbProvider(const ThumbRequestCtx& ctx) {
    for (const IThumbProvider* provider : thumbProviders()) {
        if (provider->matches(ctx)) {
            return provider;
        }
    }
    return nullptr;
}

}  // namespace

bool ThumbGenerator::isPdfExtension(const std::filesystem::path& path) {
    return file_utils::isPdfPath(path);
}

std::filesystem::path ThumbGenerator::cachePathFor(const std::filesystem::path& sourcePath) {
    std::error_code dirEc;
    const bool isDir = std::filesystem::is_directory(sourcePath, dirEc) && !dirEc;

    // Avoid expensive Windows weakly_canonical() kernel calls when sourcePath is already absolute.
    const std::filesystem::path full = sourcePath.is_absolute()
            ? sourcePath.lexically_normal()
            : resolveFullPath(sourcePath);
    std::filesystem::path out = platform::epsydoHomeDir() / "thumbs";

    const std::filesystem::path parent = full.parent_path();
    for (const std::filesystem::path& part : parent) {
        std::string utf8 = file_utils::utf8FromPath(part);
        if (utf8.empty() || utf8 == "/" || utf8 == "\\" || utf8 == ".") continue;
        std::string clean = sanitizeComponentUtf8(std::move(utf8));
        if (!clean.empty()) {
            out /= pathFromUtf8(clean);
        }
    }

    std::string filename = sanitizeComponentUtf8(file_utils::utf8FromPath(full.filename()));
    if (filename.empty()) filename = isDir ? "folder" : "image";
    const char* suffix = ".thumb512.png";
    if (isDir) {
        suffix = ".folder512v6.png";
    } else if (file_utils::isAudioPath(sourcePath)) {
        suffix = ".sine2sa4.png";
    }
    out /= pathFromUtf8(filename + suffix);
    return out;
}

void ThumbGenerator::invalidateFolderThumbCache(const std::filesystem::path& dirPath) {
    if (dirPath.empty()) return;
    std::error_code ec;
    if (!std::filesystem::is_directory(dirPath, ec) || ec) return;
    const std::filesystem::path cacheFile = cachePathFor(dirPath);
    ec.clear();
    std::filesystem::remove(cacheFile, ec);
}

bool ThumbGenerator::isThumbCacheFresh(
        const std::filesystem::path& thumbPath, const std::filesystem::path& sourcePath) {
    std::error_code ec1;
    std::error_code ec2;
    if (!std::filesystem::is_regular_file(thumbPath, ec1) || ec1) return false;
    if (std::filesystem::is_directory(sourcePath, ec2) && !ec2) {
        const auto thumbTime = std::filesystem::last_write_time(thumbPath, ec1);
        const auto srcTime = std::filesystem::last_write_time(sourcePath, ec2);
        if (ec1 || ec2) return false;
        return thumbTime >= srcTime;
    }
    const file_utils::FileStamp curStamp = file_utils::readFileStamp(sourcePath);
    if (!curStamp.valid) return false;
    const file_utils::FileStamp cachedStamp = readPngFileStamp(thumbPath);
    return cachedStamp.valid && cachedStamp == curStamp;
}

std::vector<ThumbMipLevel> ThumbGenerator::buildMipChain(
        const uint8_t* rgba, const int width, const int height, const bool opaqueEdgeClamp) {
    std::vector<ThumbMipLevel> chain;
    if (rgba == nullptr || width <= 0 || height <= 0 ||
        width > MAX_THUMB_DIM || height > MAX_THUMB_DIM) {
        return chain;
    }

    constexpr int kAlign = 1 << (THUMB_MIP_LEVELS - 1);  // 8
    const int padW = std::min(MAX_THUMB_DIM, ((width + kAlign - 1) & ~(kAlign - 1)) + kAlign);
    const int padH = std::min(MAX_THUMB_DIM, ((height + kAlign - 1) & ~(kAlign - 1)) + kAlign);

    chain.reserve(THUMB_MIP_LEVELS);
    ThumbMipLevel base;
    base.width = padW;
    base.height = padH;
    base.rgba.resize(static_cast<size_t>(padW) * static_cast<size_t>(padH) * 4u, 0);

    const size_t srcRowBytes = static_cast<size_t>(width) * 4u;
    const size_t dstRowBytes = static_cast<size_t>(padW) * 4u;
    for (int y = 0; y < height; y++) {
        uint8_t* dstRow = base.rgba.data() + static_cast<size_t>(y) * dstRowBytes;
        const uint8_t* srcRow = rgba + static_cast<size_t>(y) * srcRowBytes;
        std::memcpy(dstRow, srcRow, srcRowBytes);
        if (opaqueEdgeClamp && padW > width) {
            const uint8_t* edgePx = srcRow + static_cast<size_t>(width - 1) * 4u;
            for (int x = width; x < padW; x++) {
                std::memcpy(dstRow + static_cast<size_t>(x) * 4u, edgePx, 4u);
            }
        }
    }
    if (opaqueEdgeClamp && padH > height) {
        const uint8_t* lastRow = base.rgba.data() + static_cast<size_t>(height - 1) * dstRowBytes;
        for (int y = height; y < padH; y++) {
            std::memcpy(base.rgba.data() + static_cast<size_t>(y) * dstRowBytes, lastRow, dstRowBytes);
        }
    }
    chain.push_back(std::move(base));

    const auto& toLin = srgbToLinearLut();
    const auto& toSrgb = linearToSrgbLut();

    for (uint8_t level = 1; level < THUMB_MIP_LEVELS; level++) {
        const ThumbMipLevel& prev = chain.back();
        const int dstW = std::max(1, prev.width / 2);
        const int dstH = std::max(1, prev.height / 2);
        ThumbMipLevel next;
        next.width = dstW;
        next.height = dstH;
        next.rgba.resize(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u, 0);

        const uint8_t* src = prev.rgba.data();
        uint8_t* dst = next.rgba.data();
        const int pw = prev.width;
        const int ph = prev.height;

        for (int y = 0; y < dstH; y++) {
            const int sy0 = y * 2;
            const int sy1 = std::min(sy0 + 1, ph - 1);
            const size_t row0 = static_cast<size_t>(sy0) * static_cast<size_t>(pw) * 4u;
            const size_t row1 = static_cast<size_t>(sy1) * static_cast<size_t>(pw) * 4u;
            const size_t dRow = static_cast<size_t>(y) * static_cast<size_t>(dstW) * 4u;

            for (int x = 0; x < dstW; x++) {
                const int sx0 = x * 2;
                const int sx1 = std::min(sx0 + 1, pw - 1);
                const uint8_t* p00 = src + row0 + static_cast<size_t>(sx0) * 4u;
                const uint8_t* p10 = src + row0 + static_cast<size_t>(sx1) * 4u;
                const uint8_t* p01 = src + row1 + static_cast<size_t>(sx0) * 4u;
                const uint8_t* p11 = src + row1 + static_cast<size_t>(sx1) * 4u;
                uint8_t* out = dst + dRow + static_cast<size_t>(x) * 4u;

                if (opaqueEdgeClamp) {
                    const float r = 0.25f * (toLin[p00[0]] + toLin[p10[0]] + toLin[p01[0]] + toLin[p11[0]]);
                    const float g = 0.25f * (toLin[p00[1]] + toLin[p10[1]] + toLin[p01[1]] + toLin[p11[1]]);
                    const float b = 0.25f * (toLin[p00[2]] + toLin[p10[2]] + toLin[p01[2]] + toLin[p11[2]]);
                    out[0] = linearToSrgbByte(r, toSrgb);
                    out[1] = linearToSrgbByte(g, toSrgb);
                    out[2] = linearToSrgbByte(b, toSrgb);
                    out[3] = 255;
                } else {
                    const float a00 = static_cast<float>(p00[3]) * (1.0f / 255.0f);
                    const float a10 = static_cast<float>(p10[3]) * (1.0f / 255.0f);
                    const float a01 = static_cast<float>(p01[3]) * (1.0f / 255.0f);
                    const float a11 = static_cast<float>(p11[3]) * (1.0f / 255.0f);
                    const float sumA = a00 + a10 + a01 + a11;
                    if (sumA > 1e-6f) {
                        const float invA = 1.0f / sumA;
                        const float r = (toLin[p00[0]] * a00 + toLin[p10[0]] * a10 + toLin[p01[0]] * a01 + toLin[p11[0]] * a11) * invA;
                        const float g = (toLin[p00[1]] * a00 + toLin[p10[1]] * a10 + toLin[p01[1]] * a01 + toLin[p11[1]] * a11) * invA;
                        const float b = (toLin[p00[2]] * a00 + toLin[p10[2]] * a10 + toLin[p01[2]] * a01 + toLin[p11[2]] * a11) * invA;
                        out[0] = linearToSrgbByte(r, toSrgb);
                        out[1] = linearToSrgbByte(g, toSrgb);
                        out[2] = linearToSrgbByte(b, toSrgb);
                        out[3] = static_cast<uint8_t>(std::clamp(std::lround(sumA * 0.25f * 255.0f), 0l, 255l));
                    } else {
                        out[0] = out[1] = out[2] = out[3] = 0;
                    }
                }
            }
        }
        chain.push_back(std::move(next));
    }
    return chain;
}

bool ThumbGenerator::isHeavyJob(const std::filesystem::path& sourcePath) {
    try {
        const ThumbRequestCtx ctx = ThumbRequestCtx::make(sourcePath);
        const IThumbProvider* provider = resolveThumbProvider(ctx);
        return provider != nullptr && provider->isHeavy(ctx);
    } catch (...) {
        return false;
    }
}

CompletedThumb ThumbGenerator::generate(
        const uint64_t folderGeneration,
        const size_t fileIndex,
        const std::filesystem::path& sourcePath,
        const uint8_t bgR,
        const uint8_t bgG,
        const uint8_t bgB,
        const std::function<bool()>& isCancelled,
        const bool useMoviePosters,
        const bool allowOnlineMediaArt) const {
    CompletedThumb result;
    result.folderGeneration = folderGeneration;
    result.fileIndex = fileIndex;

    try {
        const ThumbRequestCtx ctx = ThumbRequestCtx::make(
                sourcePath, &isCancelled, useMoviePosters, allowOnlineMediaArt);
        if (ctx.cancelled()) {
            return result;
        }

        const IThumbProvider* provider = resolveThumbProvider(ctx);
        ThumbGenerationResult genResult;
        std::vector<uint8_t> rgba;
        const bool ok = (provider != nullptr) && provider->generate(ctx, genResult, rgba);
        if (ctx.cancelled()) {
            return result;
        }
        if (!ok || rgba.empty() || genResult.width <= 0 || genResult.height <= 0) {
            result.failed = true;
            return result;
        }

        result.width = genResult.width;
        result.height = genResult.height;
        result.isFullFrameThumb = genResult.isFullFrameThumb;
        result.fromMediaArt = genResult.fromMediaArt;
        result.isMoviePoster = genResult.isMoviePoster;
        result.freshlyGenerated = genResult.freshlyGenerated;
        result.bottomIsLight = computeBottomStripIsLight(
                rgba.data(), result.width, result.height, bgR, bgG, bgB);
        result.colorMask = computeDominantColorMask(
                rgba.data(), result.width, result.height);
        const bool opaqueEdgeClamp = result.isFullFrameThumb &&
                isFullyOpaqueRgba(rgba.data(), result.width, result.height);
        result.mips = buildMipChain(
                rgba.data(), result.width, result.height, opaqueEdgeClamp);
        return result;
    } catch (...) {
        result.mips.clear();
        result.width = 0;
        result.height = 0;
        result.failed = true;
        return result;
    }
}
