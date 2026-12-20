#include "thumb_generator.h"

#include "folder_index.h"
#include "image_io.h"
#include "platform.h"

#include <algorithm>
#include <array>
#include <cctype>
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

    std::string label = utf8FromPath(folderPath.filename());
    if (label.empty()) label = utf8FromPath(folderPath);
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

// Iterative in-place radix-2 Cooley-Tukey FFT (N must be a power of 2).
void fftRadix2(std::vector<float>& re, std::vector<float>& im) {
    const size_t n = re.size();
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            std::swap(re[i], re[j]);
            std::swap(im[i], im[j]);
        }
    }
    constexpr float kTwoPi = 6.28318530717958647692f;
    for (size_t len = 2; len <= n; len <<= 1) {
        const float ang = -kTwoPi / static_cast<float>(len);
        const float wLenRe = std::cos(ang);
        const float wLenIm = std::sin(ang);
        const size_t half = len >> 1;
        for (size_t i = 0; i < n; i += len) {
            float wRe = 1.0f;
            float wIm = 0.0f;
            for (size_t j = 0; j < half; j++) {
                const float uRe = re[i + j];
                const float uIm = im[i + j];
                const float vRe = re[i + j + half] * wRe - im[i + j + half] * wIm;
                const float vIm = re[i + j + half] * wIm + im[i + j + half] * wRe;
                re[i + j] = uRe + vRe;
                im[i + j] = uIm + vIm;
                re[i + j + half] = uRe - vRe;
                im[i + j + half] = uIm - vIm;
                const float nextRe = wRe * wLenRe - wIm * wLenIm;
                wIm = wRe * wLenIm + wIm * wLenRe;
                wRe = nextRe;
            }
        }
    }
}

float catmullRomSample(const std::vector<float>& pts, const float pos) {
    if (pts.empty()) return 0.0f;
    if (pts.size() == 1) return pts[0];
    const int n = static_cast<int>(pts.size());
    const float clamped = std::clamp(pos, 0.0f, static_cast<float>(n - 1));
    const int i1 = std::min(static_cast<int>(std::floor(clamped)), n - 1);
    const float t = clamped - static_cast<float>(i1);
    const float p0 = pts[static_cast<size_t>(std::max(0, i1 - 1))];
    const float p1 = pts[static_cast<size_t>(i1)];
    const float p2 = pts[static_cast<size_t>(std::min(n - 1, i1 + 1))];
    const float p3 = pts[static_cast<size_t>(std::min(n - 1, i1 + 2))];
    const float t2 = t * t;
    const float t3 = t2 * t;
    return 0.5f * ((2.0f * p1) +
                   (-p0 + p2) * t +
                   (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 +
                   (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
}

void boxBlurRgbPass(
        const std::vector<float>& src, std::vector<float>& tmp, std::vector<float>& dst,
        const int w, const int h, const int radius) {
    const float invWindow = 1.0f / static_cast<float>(radius * 2 + 1);
    // Horizontal pass
    for (int y = 0; y < h; y++) {
        const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(w) * 3u;
        float sumR = 0.0f, sumG = 0.0f, sumB = 0.0f;
        for (int dx = -radius; dx <= radius; dx++) {
            const int sx = std::clamp(dx, 0, w - 1);
            const size_t idx = rowBase + static_cast<size_t>(sx) * 3u;
            sumR += src[idx + 0];
            sumG += src[idx + 1];
            sumB += src[idx + 2];
        }
        for (int x = 0; x < w; x++) {
            const size_t outIdx = rowBase + static_cast<size_t>(x) * 3u;
            tmp[outIdx + 0] = sumR * invWindow;
            tmp[outIdx + 1] = sumG * invWindow;
            tmp[outIdx + 2] = sumB * invWindow;

            const int addX = std::min(w - 1, x + radius + 1);
            const int remX = std::max(0, x - radius);
            const size_t addIdx = rowBase + static_cast<size_t>(addX) * 3u;
            const size_t remIdx = rowBase + static_cast<size_t>(remX) * 3u;
            sumR += src[addIdx + 0] - src[remIdx + 0];
            sumG += src[addIdx + 1] - src[remIdx + 1];
            sumB += src[addIdx + 2] - src[remIdx + 2];
        }
    }
    // Vertical pass
    for (int x = 0; x < w; x++) {
        float sumR = 0.0f, sumG = 0.0f, sumB = 0.0f;
        for (int dy = -radius; dy <= radius; dy++) {
            const int sy = std::clamp(dy, 0, h - 1);
            const size_t idx = (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            sumR += tmp[idx + 0];
            sumG += tmp[idx + 1];
            sumB += tmp[idx + 2];
        }
        for (int y = 0; y < h; y++) {
            const size_t outIdx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            dst[outIdx + 0] = sumR * invWindow;
            dst[outIdx + 1] = sumG * invWindow;
            dst[outIdx + 2] = sumB * invWindow;

            const int addY = std::min(h - 1, y + radius + 1);
            const int remY = std::max(0, y - radius);
            const size_t addIdx = (static_cast<size_t>(addY) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            const size_t remIdx = (static_cast<size_t>(remY) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            sumR += tmp[addIdx + 0] - tmp[remIdx + 0];
            sumG += tmp[addIdx + 1] - tmp[remIdx + 1];
            sumB += tmp[addIdx + 2] - tmp[remIdx + 2];
        }
    }
}

std::vector<float> gaussianBlurRgb(const std::vector<float>& src, const int w, const int h, const int radius) {
    std::vector<float> a = src;
    std::vector<float> tmp(src.size(), 0.0f);
    std::vector<float> b(src.size(), 0.0f);
    for (int pass = 0; pass < 3; pass++) {
        boxBlurRgbPass(a, tmp, b, w, h, radius);
        a.swap(b);
    }
    return a;
}

std::vector<float> downsample2xRgb(const std::vector<float>& src, const int w, const int h, int& outW, int& outH) {
    outW = std::max(1, w / 2);
    outH = std::max(1, h / 2);
    std::vector<float> dst(static_cast<size_t>(outW) * static_cast<size_t>(outH) * 3u, 0.0f);
    for (int y = 0; y < outH; y++) {
        const int sy0 = y * 2;
        const int sy1 = std::min(h - 1, sy0 + 1);
        const size_t row0 = static_cast<size_t>(sy0) * static_cast<size_t>(w) * 3u;
        const size_t row1 = static_cast<size_t>(sy1) * static_cast<size_t>(w) * 3u;
        const size_t dRow = static_cast<size_t>(y) * static_cast<size_t>(outW) * 3u;
        for (int x = 0; x < outW; x++) {
            const int sx0 = x * 2;
            const int sx1 = std::min(w - 1, sx0 + 1);
            const size_t i00 = row0 + static_cast<size_t>(sx0) * 3u;
            const size_t i10 = row0 + static_cast<size_t>(sx1) * 3u;
            const size_t i01 = row1 + static_cast<size_t>(sx0) * 3u;
            const size_t i11 = row1 + static_cast<size_t>(sx1) * 3u;
            const size_t dIdx = dRow + static_cast<size_t>(x) * 3u;
            dst[dIdx + 0] = 0.25f * (src[i00 + 0] + src[i10 + 0] + src[i01 + 0] + src[i11 + 0]);
            dst[dIdx + 1] = 0.25f * (src[i00 + 1] + src[i10 + 1] + src[i01 + 1] + src[i11 + 1]);
            dst[dIdx + 2] = 0.25f * (src[i00 + 2] + src[i10 + 2] + src[i01 + 2] + src[i11 + 2]);
        }
    }
    return dst;
}

// Fast analytical anti-aliased sine-curve stroke using exact perpendicular distance via local slope.
void drawSmoothCurveColumnWise(
        std::vector<float>& buf,
        const int w,
        const int h,
        const int xStart,
        const std::vector<float>& ys,
        const float halfThickness,
        const float r,
        const float g,
        const float b) {
    const int n = static_cast<int>(ys.size());
    if (n < 2) return;
    const float aa = 1.15f;
    const float maxDist = halfThickness + aa;

    for (int i = 0; i < n; i++) {
        const int px = xStart + i;
        if (px < 0 || px >= w) continue;
        const float yc = ys[static_cast<size_t>(i)];
        const float yPrev = ys[static_cast<size_t>(std::max(0, i - 1))];
        const float yNext = ys[static_cast<size_t>(std::min(n - 1, i + 1))];
        const float slope = (i > 0 && i + 1 < n) ? (0.5f * (yNext - yPrev)) : (yNext - yPrev);
        const float invNorm = 1.0f / std::sqrt(1.0f + slope * slope);
        const float yRadius = maxDist / invNorm;

        const int yMin = std::max(0, static_cast<int>(std::floor(yc - yRadius)));
        const int yMax = std::min(h - 1, static_cast<int>(std::ceil(yc + yRadius)));
        for (int py = yMin; py <= yMax; py++) {
            const float perpDist = std::abs((static_cast<float>(py) + 0.5f) - yc) * invNorm;
            if (perpDist >= maxDist) continue;
            const float cov = 1.0f - smoothstepf(std::max(0.0f, halfThickness - 0.30f), maxDist, perpDist);
            if (cov <= 0.0f) continue;
            const size_t idx = (static_cast<size_t>(py) * static_cast<size_t>(w) + static_cast<size_t>(px)) * 3u;
            buf[idx + 0] += r * cov;
            buf[idx + 1] += g * cov;
            buf[idx + 2] += b * cov;
        }
    }
}

// Extracts constituent sine waves from 5 seconds of audio via FFT decomposition and renders
// each extracted sine wave as a distinct, layered glowing curved line (per channel for stereo).
std::vector<uint8_t> renderAudioFourierWaveformRgba(const platform::AudioPcmData& pcm, const int dim) {
    if (pcm.sampleRate <= 0 || pcm.channels <= 0 || pcm.samples.empty() || dim < 64) {
        return {};
    }

    const int channels = std::clamp(pcm.channels, 1, 2);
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

    // 2048-point Hann-windowed FFT across 24 evenly spaced slices in the 5-second window (~7.8 Hz/bin at 16 kHz).
    constexpr size_t kFftSize = 2048;
    constexpr size_t kHalfFft = kFftSize / 2;
    constexpr size_t kNumSlices = 24;
    constexpr float kTwoPi = 6.28318530717958647692f;

    std::vector<float> hann(kFftSize);
    for (size_t i = 0; i < kFftSize; i++) {
        hann[i] = 0.5f * (1.0f - std::cos(kTwoPi * static_cast<float>(i) / static_cast<float>(kFftSize - 1)));
    }

    // Define logarithmic frequency bands so we extract distinct constituent sine waves across bass -> treble.
    // Stereo: 4 extracted sine waves per channel (8 layered waves total).
    // Mono:   6 extracted sine waves across the full spectrum.
    struct FreqBand {
        float lowHz;
        float highHz;
    };
    const std::vector<FreqBand> bands = (channels == 2)
            ? std::vector<FreqBand>{{40.0f, 180.0f}, {180.0f, 550.0f}, {550.0f, 1800.0f}, {1800.0f, 7000.0f}}
            : std::vector<FreqBand>{{40.0f, 120.0f}, {120.0f, 300.0f}, {300.0f, 750.0f},
                                    {750.0f, 1800.0f}, {1800.0f, 4000.0f}, {4000.0f, 7500.0f}};
    const size_t numBands = bands.size();
    const float binHz = static_cast<float>(pcm.sampleRate) / static_cast<float>(kFftSize);

    struct ExtractedSine {
        int channel = 0;
        size_t bandIdx = 0;
        float freqHz = 220.0f;
        float amplitude = 0.5f;
        float phase = 0.0f;
        std::vector<float> env;  // 24-point 5s amplitude envelope for this extracted band
    };

    std::vector<ExtractedSine> sines;
    sines.reserve(static_cast<size_t>(channels) * numBands);

    std::vector<float> re(kFftSize, 0.0f);
    std::vector<float> im(kFftSize, 0.0f);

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
                float sample = 0.0f;
                if (idx >= 0 && static_cast<size_t>(idx) < totalFrames) {
                    sample = pcm.samples[static_cast<size_t>(idx) * static_cast<size_t>(channels) + static_cast<size_t>(ch)];
                }
                re[i] = sample * hann[i];
                im[i] = 0.0f;
            }

            fftRadix2(re, im);

            const float invScale = 1.0f / static_cast<float>(kHalfFft);
            for (size_t k = 1; k < kHalfFft; k++) {
                const float m = std::hypot(re[k], im[k]) * invScale;
                avgMag[k] += m;
                if (m > bestSliceMag[k]) {
                    bestSliceMag[k] = m;
                    bestSlicePhase[k] = std::atan2(im[k], re[k]);
                }
            }

            for (size_t b = 0; b < numBands; b++) {
                const size_t k0 = std::clamp<size_t>(
                        static_cast<size_t>(std::floor(bands[b].lowHz / binHz)), 1u, kHalfFft - 1u);
                const size_t k1 = std::clamp<size_t>(
                        static_cast<size_t>(std::ceil(bands[b].highHz / binHz)), k0, kHalfFft - 1u);
                float peakM = 0.0f;
                for (size_t k = k0; k <= k1; k++) {
                    const float m = std::hypot(re[k], im[k]) * invScale;
                    if (m > peakM) peakM = m;
                }
                bandEnv[b][s] = std::log1p(peakM * 45.0f);
            }
        }

        // Extract the dominant sine wave peak in each frequency band for this channel.
        for (size_t b = 0; b < numBands; b++) {
            const size_t k0 = std::clamp<size_t>(
                    static_cast<size_t>(std::floor(bands[b].lowHz / binHz)), 1u, kHalfFft - 1u);
            const size_t k1 = std::clamp<size_t>(
                    static_cast<size_t>(std::ceil(bands[b].highHz / binHz)), k0, kHalfFft - 1u);

            size_t peakBin = k0;
            float peakVal = -1.0f;
            for (size_t k = k0; k <= k1; k++) {
                if (avgMag[k] > peakVal) {
                    peakVal = avgMag[k];
                    peakBin = k;
                }
            }

            // Normalize this band's 5s time envelope to [0..1] with gentle smoothing.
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
        // Gentle compression so treble harmonics don't disappear next to loud bass fundamentals.
        s.amplitude = 0.22f + 0.78f * std::sqrt(norm);
    }

    // --- Render extracted sine waves into full-res stroke buffer ---
    const float baseCenterY = static_cast<float>(dim) * 0.50f;
    const float marginX = static_cast<float>(dim) * 0.075f;
    const float spanW = static_cast<float>(dim) - 2.0f * marginX;
    const int xStart = std::max(0, static_cast<int>(std::floor(marginX)));
    const int xEnd = std::min(dim - 1, static_cast<int>(std::ceil(marginX + spanW)));
    const size_t xCount = static_cast<size_t>(std::max(0, xEnd - xStart + 1));
    const float maxVisualAmp = static_cast<float>(dim) * 0.35f;

    // Color palettes: cool electric hues for Left channel, warm neon hues for Right channel.
    struct Rgb { float r, g, b; };
    static constexpr Rgb kLeftPalette[4] = {
        {0.18f, 0.44f, 1.00f},  // Deep Electric Blue (bass)
        {0.08f, 0.74f, 1.00f},  // Bright Sky Cyan (low-mid)
        {0.14f, 0.96f, 0.90f},  // Luminous Aqua (mid)
        {0.58f, 0.96f, 1.00f},  // Crisp Ice Cyan (treble)
    };
    static constexpr Rgb kRightPalette[4] = {
        {0.64f, 0.26f, 1.00f},  // Electric Violet (bass)
        {1.00f, 0.20f, 0.66f},  // Neon Magenta (low-mid)
        {1.00f, 0.38f, 0.48f},  // Hot Coral Rose (mid)
        {1.00f, 0.68f, 0.30f},  // Warm Neon Amber (treble)
    };
    static constexpr Rgb kMonoPalette[6] = {
        {0.34f, 0.26f, 1.00f},  // Indigo (sub-bass)
        {0.14f, 0.56f, 1.00f},  // Electric Blue (bass)
        {0.08f, 0.86f, 1.00f},  // Vivid Cyan (low-mid)
        {0.20f, 0.98f, 0.78f},  // Neon Mint (mid)
        {0.78f, 0.34f, 1.00f},  // Violet (upper-mid)
        {1.00f, 0.28f, 0.66f},  // Magenta-Rose (treble)
    };

    const float logMinHz = std::log(35.0f);
    const float logMaxHz = std::log(7500.0f);
    const float invLogSpan = 1.0f / (logMaxHz - logMinHz);

    std::vector<float> coreBuf(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 3u, 0.0f);
    std::vector<float> ys(xCount);

    for (const ExtractedSine& s : sines) {
        const float freqLog = std::clamp((std::log(std::max(35.0f, s.freqHz)) - logMinHz) * invLogSpan, 0.0f, 1.0f);
        // Map extracted frequency logarithmically to graceful, distinct sine cycles across the tile:
        // bass ~ 1.6-2.5 cycles, mids ~ 4-7 cycles, treble ~ 9-14 cycles.
        const float visualCycles = 1.6f + 11.5f * freqLog * (0.65f + 0.35f * freqLog);

        // Layer channels vertically with a gentle offset in the middle, tapering cleanly to 0 at both ends.
        const float chOffset = (channels == 2)
                ? ((s.channel == 0 ? -1.0f : 1.0f) * static_cast<float>(dim) * 0.022f)
                : 0.0f;
        const float bandOffset = (static_cast<float>(s.bandIdx) - 0.5f * static_cast<float>(numBands - 1)) *
                static_cast<float>(dim) * 0.007f;

        // Higher-frequency extracted sines get slightly tighter amplitude so lower waves frame them cleanly.
        const float bandAmpScale = 1.0f - 0.22f * freqLog;
        const float waveAmp = s.amplitude * maxVisualAmp * bandAmpScale;

        for (size_t i = 0; i < xCount; i++) {
            const float x = static_cast<float>(xStart + static_cast<int>(i)) + 0.5f;
            const float u = std::clamp((x - marginX) / std::max(1.0f, spanW), 0.0f, 1.0f);
            // Smooth non-linear bell taper (0 at both ends, curving up to full vertical amplitude in the middle).
            const float sinPiU = std::sin(3.14159265359f * u);
            const float taper = std::pow(std::max(0.0f, sinPiU), 1.65f);
            const float envSample = std::clamp(catmullRomSample(s.env, u * static_cast<float>(kNumSlices - 1)), 0.0f, 1.0f);
            const float modAmp = waveAmp * (0.52f + 0.48f * envSample) * taper;
            const float centerY = baseCenterY + (chOffset + bandOffset) * taper;
            ys[i] = centerY - modAmp * std::sin(kTwoPi * visualCycles * u + s.phase);
        }

        Rgb col = (channels == 2)
                ? (s.channel == 0 ? kLeftPalette[s.bandIdx % 4u] : kRightPalette[s.bandIdx % 4u])
                : kMonoPalette[s.bandIdx % 6u];
        const float intensity = 0.62f + 0.38f * s.amplitude;
        const float halfThick = (1.65f - 0.45f * freqLog) * (static_cast<float>(dim) / 512.0f);
        drawSmoothCurveColumnWise(
                coreBuf, dim, dim, xStart, ys, halfThick,
                col.r * intensity, col.g * intensity, col.b * intensity);
    }

    // --- Fast half-res multi-scale optical neon glow (256x256 = 4x fewer pixels, restrained crisp halo) ---
    int halfW = 0, halfH = 0;
    const std::vector<float> halfCore = downsample2xRgb(coreBuf, dim, dim, halfW, halfH);
    const std::vector<float> tightGlow = gaussianBlurRgb(halfCore, halfW, halfH, std::max(1, halfW / 128));  // ~2px @ 256
    const std::vector<float> wideGlow = gaussianBlurRgb(halfCore, halfW, halfH, std::max(3, halfW / 42));    // ~6px @ 256

    // --- Composite glow + crisp sine curves onto a fully transparent RGBA8 canvas ---
    const auto& toSrgb = linearToSrgbLut();
    std::vector<uint8_t> rgba(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 0);

    for (int y = 0; y < dim; y++) {
        // Bilinear vertical coords in half-res glow buffers
        const float gyf = std::clamp((static_cast<float>(y) + 0.5f) * 0.5f - 0.5f, 0.0f, static_cast<float>(halfH - 1));
        const int gy0 = static_cast<int>(gyf);
        const int gy1 = std::min(halfH - 1, gy0 + 1);
        const float wy = gyf - static_cast<float>(gy0);
        const size_t gRow0 = static_cast<size_t>(gy0) * static_cast<size_t>(halfW) * 3u;
        const size_t gRow1 = static_cast<size_t>(gy1) * static_cast<size_t>(halfW) * 3u;
        const size_t cRow = static_cast<size_t>(y) * static_cast<size_t>(dim) * 3u;
        const size_t oRow = static_cast<size_t>(y) * static_cast<size_t>(dim) * 4u;

        for (int x = 0; x < dim; x++) {
            const float gxf = std::clamp((static_cast<float>(x) + 0.5f) * 0.5f - 0.5f, 0.0f, static_cast<float>(halfW - 1));
            const int gx0 = static_cast<int>(gxf);
            const int gx1 = std::min(halfW - 1, gx0 + 1);
            const float wx = gxf - static_cast<float>(gx0);
            const float w00 = (1.0f - wx) * (1.0f - wy);
            const float w10 = wx * (1.0f - wy);
            const float w01 = (1.0f - wx) * wy;
            const float w11 = wx * wy;

            const size_t gi00 = gRow0 + static_cast<size_t>(gx0) * 3u;
            const size_t gi10 = gRow0 + static_cast<size_t>(gx1) * 3u;
            const size_t gi01 = gRow1 + static_cast<size_t>(gx0) * 3u;
            const size_t gi11 = gRow1 + static_cast<size_t>(gx1) * 3u;

            const float tR = w00 * tightGlow[gi00 + 0] + w10 * tightGlow[gi10 + 0] + w01 * tightGlow[gi01 + 0] + w11 * tightGlow[gi11 + 0];
            const float tG = w00 * tightGlow[gi00 + 1] + w10 * tightGlow[gi10 + 1] + w01 * tightGlow[gi01 + 1] + w11 * tightGlow[gi11 + 1];
            const float tB = w00 * tightGlow[gi00 + 2] + w10 * tightGlow[gi10 + 2] + w01 * tightGlow[gi01 + 2] + w11 * tightGlow[gi11 + 2];

            const float wR = w00 * wideGlow[gi00 + 0] + w10 * wideGlow[gi10 + 0] + w01 * wideGlow[gi01 + 0] + w11 * wideGlow[gi11 + 0];
            const float wG = w00 * wideGlow[gi00 + 1] + w10 * wideGlow[gi10 + 1] + w01 * wideGlow[gi01 + 1] + w11 * wideGlow[gi11 + 1];
            const float wB = w00 * wideGlow[gi00 + 2] + w10 * wideGlow[gi10 + 2] + w01 * wideGlow[gi01 + 2] + w11 * wideGlow[gi11 + 2];

            const size_t cIdx = cRow + static_cast<size_t>(x) * 3u;
            const float coreR = coreBuf[cIdx + 0];
            const float coreG = coreBuf[cIdx + 1];
            const float coreB = coreBuf[cIdx + 2];
            const float hot = std::max({coreR, coreG, coreB}) * 0.08f;

            float emR = wR * 0.34f + tR * 0.40f + coreR * 1.00f + hot;
            float emG = wG * 0.34f + tG * 0.40f + coreG * 1.00f + hot;
            float emB = wB * 0.34f + tB * 0.40f + coreB * 1.00f + hot;

            // Smooth HDR roll-off in linear light
            emR = emR / (1.0f + 0.72f * emR);
            emG = emG / (1.0f + 0.72f * emG);
            emB = emB / (1.0f + 0.72f * emB);

            // Convert emitted linear light to straight-alpha RGBA using sRGB-shaped alpha so the
            // faint outer glow fades smoothly to 0 with zero quantization cliff or halo banding.
            const float peak = std::clamp(std::max({emR, emG, emB}), 0.0f, 1.0f);
            const uint8_t aByte = linearToSrgbByte(peak, toSrgb);
            if (aByte > 0) {
                const float aLin = static_cast<float>(aByte) * (1.0f / 255.0f);
                const float invA = 1.0f / aLin;
                const size_t oIdx = oRow + static_cast<size_t>(x) * 4u;
                rgba[oIdx + 0] = linearToSrgbByte(emR * invA, toSrgb);
                rgba[oIdx + 1] = linearToSrgbByte(emG * invA, toSrgb);
                rgba[oIdx + 2] = linearToSrgbByte(emB * invA, toSrgb);
                rgba[oIdx + 3] = aByte;
            }
        }
    }
    return rgba;
}

}  // namespace

bool ThumbGenerator::isPdfExtension(const std::filesystem::path& path) {
    std::string ext = utf8FromPath(path.extension());
    for (char& ch : ext) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return ext == ".pdf";
}

std::filesystem::path ThumbGenerator::cachePathFor(const std::filesystem::path& sourcePath) {
    // Avoid expensive Windows weakly_canonical() kernel calls when sourcePath is already absolute.
    const std::filesystem::path full = sourcePath.is_absolute()
            ? sourcePath.lexically_normal()
            : resolveFullPath(sourcePath);
    std::filesystem::path out = platform::epsydoHomeDir() / "thumbs";

    const std::filesystem::path parent = full.parent_path();
    for (const std::filesystem::path& part : parent) {
        std::string utf8 = utf8FromPath(part);
        if (utf8.empty() || utf8 == "/" || utf8 == "\\" || utf8 == ".") continue;
        std::string clean = sanitizeComponentUtf8(std::move(utf8));
        if (!clean.empty()) {
            out /= pathFromUtf8(clean);
        }
    }

    std::string filename = sanitizeComponentUtf8(utf8FromPath(full.filename()));
    if (filename.empty()) filename = "image";
    const char* suffix = isSupportedAudioExtension(sourcePath) ? ".sine2sa2.png" : ".thumb512.png";
    out /= pathFromUtf8(filename + suffix);
    return out;
}

bool ThumbGenerator::isThumbCacheFresh(
        const std::filesystem::path& thumbPath, const std::filesystem::path& sourcePath) {
    std::error_code ec1;
    std::error_code ec2;
    if (!std::filesystem::is_regular_file(thumbPath, ec1) || ec1) return false;
    const auto thumbTime = std::filesystem::last_write_time(thumbPath, ec1);
    const auto srcTime = std::filesystem::last_write_time(sourcePath, ec2);
    if (ec1 || ec2) return false;
    return thumbTime >= srcTime;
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
        std::error_code ec;
        if (std::filesystem::is_directory(sourcePath, ec) && !ec) {
            return false;
        }
        if (isPdfExtension(sourcePath)) {
            if (isThumbCacheFresh(cachePathFor(sourcePath), sourcePath)) return false;
            return safeFileSize(sourcePath) > LARGE_PDF_THRESHOLD_BYTES;
        }
        if (isSupportedVideoExtension(sourcePath)) {
            return !isThumbCacheFresh(cachePathFor(sourcePath), sourcePath);
        }
        if (isSupportedAudioExtension(sourcePath)) {
            return !isThumbCacheFresh(cachePathFor(sourcePath), sourcePath);
        }
        if (FolderIndex::isSupportedImageExtension(sourcePath)) {
            if (isThumbCacheFresh(cachePathFor(sourcePath), sourcePath)) return false;
            return safeFileSize(sourcePath) > LARGE_IMAGE_THRESHOLD_BYTES;
        }
        return safeFileSize(sourcePath) > LARGE_SHELL_FILE_THRESHOLD_BYTES;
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
        const std::function<bool()>& isCancelled) const {
    CompletedThumb result;
    result.folderGeneration = folderGeneration;
    result.fileIndex = fileIndex;

    auto cancelled = [&]() -> bool {
        return isCancelled && isCancelled();
    };

    try {
        if (cancelled()) {
            return result;
        }

        auto finalizeContrast = [&]() {
            if (!result.rgba.empty() && result.width > 0 && result.height > 0) {
                result.bottomIsLight = computeBottomStripIsLight(
                        result.rgba.data(), result.width, result.height, bgR, bgG, bgB);
                result.colorMask = computeDominantColorMask(
                        result.rgba.data(), result.width, result.height);
                result.mips = buildMipChain(
                        result.rgba.data(), result.width, result.height, result.isFullFrameThumb);
            }
        };

        auto applyRgbaBitmap = [&](platform::RgbaBitmap& bmp, const bool isDir, const bool forceFullFrame = false) -> bool {
            if (bmp.width <= 0 || bmp.height <= 0 || bmp.rgba.empty()) return false;
            int dstW = bmp.width;
            int dstH = bmp.height;
            if (dstW > MAX_THUMB_DIM || dstH > MAX_THUMB_DIM) {
                const double scale = std::min(
                        static_cast<double>(MAX_THUMB_DIM) / static_cast<double>(dstW),
                        static_cast<double>(MAX_THUMB_DIM) / static_cast<double>(dstH));
                dstW = std::clamp(static_cast<int>(std::lround(dstW * scale)), 1, MAX_THUMB_DIM);
                dstH = std::clamp(static_cast<int>(std::lround(dstH * scale)), 1, MAX_THUMB_DIM);
                result.rgba = resizeRgbaSrgb(bmp.rgba.data(), bmp.width, bmp.height, dstW, dstH);
            } else {
                result.rgba = std::move(bmp.rgba);
            }
            if (result.rgba.empty()) return false;
            result.width = dstW;
            result.height = dstH;
            result.isFullFrameThumb = forceFullFrame ||
                    (!isDir && bmp.isThumbnail && isOpaqueFullFrameThumbnail(result.rgba.data(), dstW, dstH));
            finalizeContrast();
            return true;
        };

        auto loadCachedPng = [&](const std::filesystem::path& cachedPath, const bool fullFrame = true) -> bool {
            if (!isThumbCacheFresh(cachedPath, sourcePath)) return false;
            LoadedImage cached = decodeImageFile(cachedPath);
            if (cached.pixels == nullptr ||
                cached.width <= 0 || cached.height <= 0 ||
                cached.width > MAX_THUMB_DIM || cached.height > MAX_THUMB_DIM) {
                return false;
            }
            result.width = cached.width;
            result.height = cached.height;
            const size_t bytes = static_cast<size_t>(cached.width) * static_cast<size_t>(cached.height) * 4u;
            result.rgba.resize(bytes);
            std::memcpy(result.rgba.data(), cached.pixels, bytes);
            result.isFullFrameThumb = fullFrame;
            finalizeContrast();
            return true;
        };

        std::error_code dirEc;
        const bool isDir = std::filesystem::is_directory(sourcePath, dirEc) && !dirEc;
        const bool isImage = !isDir && FolderIndex::isSupportedImageExtension(sourcePath);
        const bool isVideo = !isDir && !isImage && isSupportedVideoExtension(sourcePath);
        const bool isAudio = !isDir && !isImage && !isVideo && isSupportedAudioExtension(sourcePath);
        const bool isPdf = !isDir && !isImage && !isVideo && !isAudio && isPdfExtension(sourcePath);

        // --- 1. Supported images ---
        if (isImage) {
            const std::filesystem::path thumbPath = cachePathFor(sourcePath);
            if (loadCachedPng(thumbPath)) return result;
            if (cancelled()) return result;

            LoadedImage source = decodeImageFile(sourcePath);
            if (source.pixels == nullptr || source.width <= 0 || source.height <= 0) {
                result.failed = true;
                return result;
            }
            if (cancelled()) return result;

            int dstW = source.width;
            int dstH = source.height;
            if (source.width > MAX_THUMB_DIM || source.height > MAX_THUMB_DIM) {
                const double scale = std::min(
                        static_cast<double>(MAX_THUMB_DIM) / static_cast<double>(source.width),
                        static_cast<double>(MAX_THUMB_DIM) / static_cast<double>(source.height));
                dstW = std::clamp(static_cast<int>(std::lround(source.width * scale)), 1, MAX_THUMB_DIM);
                dstH = std::clamp(static_cast<int>(std::lround(source.height * scale)), 1, MAX_THUMB_DIM);
                result.rgba = resizeRgbaSrgb(source.pixels, source.width, source.height, dstW, dstH);
            } else {
                const size_t bytes = static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u;
                result.rgba.resize(bytes);
                std::memcpy(result.rgba.data(), source.pixels, bytes);
            }
            if (result.rgba.empty()) {
                result.failed = true;
                return result;
            }
            result.width = dstW;
            result.height = dstH;
            result.isFullFrameThumb = true;
            finalizeContrast();
            if (!cancelled()) {
                writePngFileAtomic(thumbPath, result.rgba.data(), dstW, dstH);
            }
            return result;
        }

        // --- 2. PDFs: disk cache + native first-page render for large PDFs (>20 MB) or Shell fallback ---
        if (isPdf) {
            const std::filesystem::path pdfThumbPath = cachePathFor(sourcePath);
            if (loadCachedPng(pdfThumbPath)) return result;
            if (cancelled()) return result;

            const uint64_t fileSize = safeFileSize(sourcePath);
            platform::RgbaBitmap fallbackIcon;

            if (fileSize <= LARGE_PDF_THRESHOLD_BYTES) {
                platform::ShellThumbResult shellRes = platform::extractFileThumbnailRgbaEx(
                        sourcePath,
                        MAX_THUMB_DIM,
                        platform::ShellThumbMode::PreferThumbnail,
                        SHELL_TIMEOUT_MS,
                        isCancelled);
                if (cancelled()) return result;
                if (!shellRes.timedOut && shellRes.bitmap.isThumbnail &&
                    applyRgbaBitmap(shellRes.bitmap, false)) {
                    if (result.isFullFrameThumb && !cancelled()) {
                        writePngFileAtomic(pdfThumbPath, result.rgba.data(), result.width, result.height);
                    }
                    return result;
                }
                if (!shellRes.timedOut && !shellRes.bitmap.rgba.empty()) {
                    fallbackIcon = std::move(shellRes.bitmap);
                }
            }

            if (cancelled()) return result;

            // Large PDF (>20 MB), or Shell timed out / returned only a generic icon:
            // render page 1 natively with Windows.Data.Pdf and persist to disk cache.
            platform::RgbaBitmap pdfPage = platform::renderPdfFirstPageRgba(
                    sourcePath, MAX_THUMB_DIM, PDF_RENDER_TIMEOUT_MS, isCancelled);
            if (cancelled()) return result;
            if (applyRgbaBitmap(pdfPage, false, /*forceFullFrame=*/true)) {
                if (!cancelled()) {
                    writePngFileAtomic(pdfThumbPath, result.rgba.data(), result.width, result.height);
                }
                return result;
            }

            if (applyRgbaBitmap(fallbackIcon, false)) {
                return result;
            }
            platform::RgbaBitmap extIcon = platform::extractFileTypeIconRgba(sourcePath, false, MAX_THUMB_DIM);
            if (applyRgbaBitmap(extIcon, false)) {
                return result;
            }
            result.failed = true;
            return result;
        }

        // --- 3. Videos: disk cache -> instant Shell cache check -> parallel ffmpeg -> icon fallback ---
        if (isVideo) {
            const std::filesystem::path videoThumbPath = cachePathFor(sourcePath);
            if (loadCachedPng(videoThumbPath)) return result;
            if (cancelled()) return result;

            // Use CacheOnly so uncached videos never stall on the single Shell STA thread.
            platform::ShellThumbResult shellRes = platform::extractFileThumbnailRgbaEx(
                    sourcePath,
                    MAX_THUMB_DIM,
                    platform::ShellThumbMode::CacheOnly,
                    SHELL_CACHE_ONLY_TIMEOUT_MS,
                    isCancelled);
            if (cancelled()) return result;
            if (!shellRes.timedOut && shellRes.bitmap.isThumbnail &&
                applyRgbaBitmap(shellRes.bitmap, false)) {
                return result;
            }

            if (!cancelled() &&
                platform::extractVideoThumbnailPng(sourcePath, videoThumbPath, MAX_THUMB_DIM)) {
                if (loadCachedPng(videoThumbPath)) return result;
            }

            if (cancelled()) return result;
            platform::RgbaBitmap extIcon = platform::extractFileTypeIconRgba(sourcePath, false, MAX_THUMB_DIM);
            if (applyRgbaBitmap(extIcon, false)) {
                return result;
            }
            result.failed = true;
            return result;
        }

        // --- 3b. Audio files: disk cache -> 2s FFT layered glowing sine waves (transparent alpha) -> icon fallback ---
        if (isAudio) {
            const std::filesystem::path audioThumbPath = cachePathFor(sourcePath);
            if (loadCachedPng(audioThumbPath, /*fullFrame=*/false)) return result;
            if (cancelled()) return result;

            const platform::AudioPcmData pcm = platform::extractAudioPcm(
                    sourcePath, /*maxSeconds=*/3.0, /*targetSampleRate=*/16000, /*timeoutMs=*/5000, isCancelled);
            if (cancelled()) return result;

            if (!pcm.samples.empty()) {
                std::vector<uint8_t> waveRgba = renderAudioFourierWaveformRgba(pcm, MAX_THUMB_DIM);
                if (!waveRgba.empty()) {
                    result.width = MAX_THUMB_DIM;
                    result.height = MAX_THUMB_DIM;
                    result.rgba = std::move(waveRgba);
                    result.isFullFrameThumb = false;
                    finalizeContrast();
                    if (!cancelled()) {
                        writePngFileAtomic(audioThumbPath, result.rgba.data(), result.width, result.height);
                    }
                    return result;
                }
            }

            if (cancelled()) return result;
            platform::RgbaBitmap extIcon = platform::extractFileTypeIconRgba(sourcePath, false, MAX_THUMB_DIM);
            if (applyRgbaBitmap(extIcon, false)) {
                return result;
            }
            result.failed = true;
            return result;
        }

        // --- 4. Directories & other non-image files ---
        if (!isDir && safeFileSize(sourcePath) > LARGE_SHELL_FILE_THRESHOLD_BYTES) {
            // Try already-cached Shell thumbnail first; if absent, allow a bounded Shell call
            // (already isolated on the heavy worker lane) with fast extension-icon fallback.
            platform::ShellThumbResult cachedRes = platform::extractFileThumbnailRgbaEx(
                    sourcePath,
                    MAX_THUMB_DIM,
                    platform::ShellThumbMode::CacheOnly,
                    SHELL_CACHE_ONLY_TIMEOUT_MS,
                    isCancelled);
            if (cancelled()) return result;
            if (!cachedRes.timedOut && cachedRes.bitmap.isThumbnail &&
                applyRgbaBitmap(cachedRes.bitmap, false)) {
                return result;
            }
        }

        platform::ShellThumbResult shellRes = platform::extractFileThumbnailRgbaEx(
                sourcePath,
                MAX_THUMB_DIM,
                isDir ? platform::ShellThumbMode::Default : platform::ShellThumbMode::PreferThumbnail,
                SHELL_TIMEOUT_MS,
                isCancelled);
        if (cancelled()) return result;
        if (!shellRes.timedOut && applyRgbaBitmap(shellRes.bitmap, isDir)) {
            return result;
        }

        if (isDir) {
            result.width = MAX_THUMB_DIM;
            result.height = MAX_THUMB_DIM;
            result.rgba = renderFolderTileRgba(sourcePath, MAX_THUMB_DIM);
            result.isFullFrameThumb = false;
            finalizeContrast();
            return result;
        }

        // Hung/failed Shell fallback: instant extension-based OS icon without touching file contents.
        platform::RgbaBitmap extIcon = platform::extractFileTypeIconRgba(sourcePath, false, MAX_THUMB_DIM);
        if (applyRgbaBitmap(extIcon, false)) {
            return result;
        }
        result.failed = true;
        return result;
    } catch (...) {
        result.rgba.clear();
        result.mips.clear();
        result.width = 0;
        result.height = 0;
        result.failed = true;
        return result;
    }
}
