#include "media/audio_waveform.hpp"

#include <algorithm>
#include <cmath>

namespace audio_vis {
namespace {

inline float smoothstepf(const float edge0, const float edge1, const float x) {
    if (edge1 <= edge0) return (x >= edge1) ? 1.0f : 0.0f;
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

void boxBlurRgbPass(
        const std::vector<float>& src,
        std::vector<float>& tmp,
        std::vector<float>& dst,
        const int w,
        const int h,
        const int radius) {
    if (w <= 0 || h <= 0) return;
    const float invWindow = 1.0f / static_cast<float>(radius * 2 + 1);

    // Horizontal sliding-window pass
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
            tmp[outIdx + 0] = std::max(0.0f, sumR * invWindow);
            tmp[outIdx + 1] = std::max(0.0f, sumG * invWindow);
            tmp[outIdx + 2] = std::max(0.0f, sumB * invWindow);

            const int addX = std::min(w - 1, x + radius + 1);
            const int remX = std::max(0, x - radius);
            const size_t addIdx = rowBase + static_cast<size_t>(addX) * 3u;
            const size_t remIdx = rowBase + static_cast<size_t>(remX) * 3u;
            sumR += src[addIdx + 0] - src[remIdx + 0];
            sumG += src[addIdx + 1] - src[remIdx + 1];
            sumB += src[addIdx + 2] - src[remIdx + 2];
        }
    }

    // Vertical sliding-window pass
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
            dst[outIdx + 0] = std::max(0.0f, sumR * invWindow);
            dst[outIdx + 1] = std::max(0.0f, sumG * invWindow);
            dst[outIdx + 2] = std::max(0.0f, sumB * invWindow);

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

void gaussianBlurRgbReuse(
        const std::vector<float>& src,
        const int w,
        const int h,
        const int radius,
        std::vector<float>& tmp,
        std::vector<float>& work,
        std::vector<float>& dst) {
    if (w <= 0 || h <= 0) return;
    if (radius <= 0) {
        std::copy(src.begin(), src.end(), dst.begin());
        return;
    }
    // 3-pass separable box blur closely approximates a Gaussian in O(W*H) time with zero allocations.
    boxBlurRgbPass(src, tmp, dst, w, h, radius);
    boxBlurRgbPass(dst, tmp, work, w, h, radius);
    boxBlurRgbPass(work, tmp, dst, w, h, radius);
}

void downsample2xRgbReuse(
        const std::vector<float>& src,
        const int w,
        const int h,
        std::vector<float>& dst,
        const int outW,
        const int outH) {
    for (int y = 0; y < outH; y++) {
        const int sy0 = std::min(h - 1, y * 2);
        const int sy1 = std::min(h - 1, sy0 + 1);
        const size_t row0 = static_cast<size_t>(sy0) * static_cast<size_t>(w) * 3u;
        const size_t row1 = static_cast<size_t>(sy1) * static_cast<size_t>(w) * 3u;
        const size_t dRow = static_cast<size_t>(y) * static_cast<size_t>(outW) * 3u;
        for (int x = 0; x < outW; x++) {
            const int sx0 = std::min(w - 1, x * 2);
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
    const float innerEdge = std::max(0.0f, halfThickness - 0.30f);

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
            const float cov = 1.0f - smoothstepf(innerEdge, maxDist, perpDist);
            if (cov <= 0.0f) continue;
            const size_t idx = (static_cast<size_t>(py) * static_cast<size_t>(w) + static_cast<size_t>(px)) * 3u;
            buf[idx + 0] += r * cov;
            buf[idx + 1] += g * cov;
            buf[idx + 2] += b * cov;
        }
    }
}

}  // namespace

std::span<const FreqBand> frequencyBandsForChannels(const int channels, const bool liveProfile) {
    static constexpr std::array<FreqBand, 6> kStaticMonoBands = {{
        {35.0f, 120.0f}, {120.0f, 300.0f}, {300.0f, 750.0f},
        {750.0f, 1800.0f}, {1800.0f, 4000.0f}, {4000.0f, 7500.0f},
    }};
    static constexpr std::array<FreqBand, 6> kLiveMonoBands = {{
        {30.0f, 110.0f}, {110.0f, 280.0f}, {280.0f, 700.0f},
        {700.0f, 1600.0f}, {1600.0f, 3600.0f}, {3600.0f, 7500.0f},
    }};
    static constexpr std::array<FreqBand, 4> kStaticStereoBands = {{
        {35.0f, 180.0f}, {180.0f, 550.0f}, {550.0f, 1800.0f}, {1800.0f, 7000.0f},
    }};
    static constexpr std::array<FreqBand, 4> kLiveStereoBands = {{
        {30.0f, 160.0f}, {160.0f, 600.0f}, {600.0f, 2200.0f}, {2200.0f, 7500.0f},
    }};
    static constexpr std::array<FreqBand, 2> kQuadBands = {{
        {25.0f, 450.0f}, {450.0f, 7500.0f},
    }};
    static constexpr std::array<FreqBand, 1> kFullRangeBand = {{
        {25.0f, 7500.0f},
    }};

    if (channels <= 1) {
        return liveProfile ? std::span<const FreqBand>(kLiveMonoBands)
                           : std::span<const FreqBand>(kStaticMonoBands);
    }
    if (channels == 2) {
        return liveProfile ? std::span<const FreqBand>(kLiveStereoBands)
                           : std::span<const FreqBand>(kStaticStereoBands);
    }
    if (channels <= 4) {
        return std::span<const FreqBand>(kQuadBands);
    }
    return std::span<const FreqBand>(kFullRangeBand);
}

std::pair<size_t, size_t> bandBinRange(const FreqBand& band, const float binHz, const size_t halfFft) {
    if (binHz <= 0.0f || halfFft < 2u) return {1u, 1u};
    const size_t maxBin = halfFft - 1u;
    const size_t k0 = std::clamp<size_t>(
            static_cast<size_t>(std::floor(band.lowHz / binHz)), 1u, maxBin);
    const size_t k1 = std::clamp<size_t>(
            static_cast<size_t>(std::ceil(band.highHz / binHz)), k0, maxBin);
    return {k0, k1};
}

float normalizedFreqLog(const float freqHz) {
    static const float kLogMinHz = std::log(30.0f);
    static const float kInvLogSpan = 1.0f / (std::log(7500.0f) - kLogMinHz);
    return std::clamp((std::log(std::max(30.0f, freqHz)) - kLogMinHz) * kInvLogSpan, 0.0f, 1.0f);
}

Rgb waveColor(const int channels, const int channel, const size_t bandIdx, const size_t numBands) {
    if (channels <= 1) {
        return kMonoPalette[bandIdx % kMonoPalette.size()];
    }
    if (channels == 2) {
        return (channel == 0)
                ? kLeftPalette[bandIdx % kLeftPalette.size()]
                : kRightPalette[bandIdx % kRightPalette.size()];
    }
    Rgb col = kMultiChPalette[static_cast<size_t>(std::max(0, channel)) % kMultiChPalette.size()];
    if (numBands == 2u && bandIdx == 1u) {
        col.r = std::min(1.0f, col.r * 0.85f + 0.22f);
        col.g = std::min(1.0f, col.g * 0.85f + 0.22f);
        col.b = std::min(1.0f, col.b * 0.85f + 0.22f);
    }
    return col;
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
    for (size_t len = 2; len <= n; len <<= 1) {
        const float ang = -kTwoPi / static_cast<float>(len);
        const float wLenRe = std::cos(ang);
        const float wLenIm = std::sin(ang);
        const size_t half = len >> 1;
        for (size_t i = 0; i < n; i += len) {
            float wRe = 1.0f;
            float wIm = 0.0f;
            for (size_t j = 0; j < half; j++) {
                const size_t uIdx = i + j;
                const size_t vIdx = i + j + half;
                const float uRe = re[uIdx];
                const float uIm = im[uIdx];
                const float vRe = re[vIdx] * wRe - im[vIdx] * wIm;
                const float vIm = re[vIdx] * wIm + im[vIdx] * wRe;
                re[uIdx] = uRe + vRe;
                im[uIdx] = uIm + vIm;
                re[vIdx] = uRe - vRe;
                im[vIdx] = uIm - vIm;
                const float nextRe = wRe * wLenRe - wIm * wLenIm;
                wIm = wRe * wLenIm + wIm * wLenRe;
                wRe = nextRe;
            }
        }
    }
}

void fillHannWindow(std::vector<float>& out, const size_t n) {
    out.resize(n);
    if (n == 0) return;
    if (n == 1) {
        out[0] = 1.0f;
        return;
    }
    const float invDenom = kTwoPi / static_cast<float>(n - 1u);
    for (size_t i = 0; i < n; i++) {
        out[i] = 0.5f * (1.0f - std::cos(invDenom * static_cast<float>(i)));
    }
}

float catmullRomSample(const float* pts, const size_t count, const float pos) {
    if (pts == nullptr || count == 0) return 0.0f;
    if (count == 1) return pts[0];
    const int n = static_cast<int>(count);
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

float catmullRomSample(const std::vector<float>& pts, const float pos) {
    return catmullRomSample(pts.data(), pts.size(), pos);
}

const std::array<uint8_t, 4097>& linearToSrgbLut() {
    static const std::array<uint8_t, 4097> lut = []() {
        std::array<uint8_t, 4097> t{};
        for (size_t i = 0; i <= 4096u; i++) {
            const float lin = static_cast<float>(i) / 4096.0f;
            const float s = (lin <= 0.0031308f)
                    ? (12.92f * lin)
                    : (1.055f * std::pow(lin, 1.0f / 2.4f) - 0.055f);
            t[i] = static_cast<uint8_t>(std::clamp(std::lround(s * 255.0f), 0l, 255l));
        }
        return t;
    }();
    return lut;
}

uint8_t linearToSrgbByte(const float lin, const std::array<uint8_t, 4097>& lut) {
    if (lin <= 0.0f) return 0;
    if (lin >= 1.0f) return 255;
    return lut[static_cast<size_t>(lin * 4096.0f + 0.5f)];
}

AudioWaveformRenderer::AudioWaveformRenderer(const int dim) {
    fillHannWindow(scratch_.hann, kFftSize);
    scratch_.fftRe.assign(kFftSize, 0.0f);
    scratch_.fftIm.assign(kFftSize, 0.0f);
    if (dim > 0) {
        configure(dim);
    }
}

void AudioWaveformRenderer::configure(const int dim) {
    if (dim <= 0 || scratch_.dim == dim) return;

    scratch_.dim = dim;
    scratch_.halfW = std::max(1, dim / 2);
    scratch_.halfH = std::max(1, dim / 2);
    scratch_.baseCenterY = static_cast<float>(dim) * 0.48f;
    scratch_.marginX = static_cast<float>(dim) * 0.02f;
    scratch_.spanW = static_cast<float>(dim) - 2.0f * scratch_.marginX;
    scratch_.xStart = std::max(0, static_cast<int>(std::floor(scratch_.marginX)));
    const int xEnd = std::min(dim - 1, static_cast<int>(std::ceil(scratch_.marginX + scratch_.spanW)));
    scratch_.xCount = static_cast<size_t>(std::max(0, xEnd - scratch_.xStart + 1));
    scratch_.maxVisualAmp = static_cast<float>(dim) * 0.36f;

    // Precompute horizontal parameter and smooth non-linear bell taper (0 at both ends).
    scratch_.uTable.resize(scratch_.xCount);
    scratch_.taperTable.resize(scratch_.xCount);
    scratch_.ys.resize(scratch_.xCount);
    const float safeSpanW = std::max(1.0f, scratch_.spanW);
    for (size_t i = 0; i < scratch_.xCount; i++) {
        const float x = static_cast<float>(scratch_.xStart + static_cast<int>(i)) + 0.5f;
        const float u = std::clamp((x - scratch_.marginX) / safeSpanW, 0.0f, 1.0f);
        scratch_.uTable[i] = u;
        const float sinPiU = std::sin(kPi * u);
        scratch_.taperTable[i] = std::pow(std::max(0.0f, sinPiU), 1.65f);
    }

    const size_t fullRgbCount = static_cast<size_t>(dim) * static_cast<size_t>(dim) * 3u;
    const size_t halfRgbCount = static_cast<size_t>(scratch_.halfW) * static_cast<size_t>(scratch_.halfH) * 3u;
    scratch_.coreBuf.assign(fullRgbCount, 0.0f);
    scratch_.halfCore.assign(halfRgbCount, 0.0f);
    scratch_.blurTmp.assign(halfRgbCount, 0.0f);
    scratch_.blurWork.assign(halfRgbCount, 0.0f);
    scratch_.tightGlow.assign(halfRgbCount, 0.0f);
    scratch_.wideGlow.assign(halfRgbCount, 0.0f);
}

void AudioWaveformRenderer::beginFrame(const int dim) {
    configure(dim);
    std::fill(scratch_.coreBuf.begin(), scratch_.coreBuf.end(), 0.0f);
}

void AudioWaveformRenderer::runWindowedFft(const float* samples, const size_t count) {
    if (samples == nullptr || count == 0) return;
    if (scratch_.hann.size() != count) {
        fillHannWindow(scratch_.hann, count);
    }
    if (scratch_.fftRe.size() != count) {
        scratch_.fftRe.resize(count);
        scratch_.fftIm.resize(count);
    }
    for (size_t i = 0; i < count; i++) {
        scratch_.fftRe[i] = samples[i] * scratch_.hann[i];
        scratch_.fftIm[i] = 0.0f;
    }
    fftRadix2(scratch_.fftRe, scratch_.fftIm);
}

void AudioWaveformRenderer::analyzeChannelBands(
        const float* samples,
        const size_t count,
        const float sampleRate,
        const std::span<const FreqBand> bands,
        float* outEnergy,
        float* outPeakFreqHz) {
    if (samples == nullptr || count < 2u || sampleRate <= 0.0f || outEnergy == nullptr || outPeakFreqHz == nullptr) {
        return;
    }
    runWindowedFft(samples, count);
    const size_t halfFft = count / 2u;
    const float binHz = sampleRate / static_cast<float>(count);
    const float invScale = 1.0f / static_cast<float>(halfFft);
    for (size_t b = 0; b < bands.size(); b++) {
        const auto [k0, k1] = bandBinRange(bands[b], binHz, halfFft);
        size_t peakBin = k0;
        float peakM = 0.0f;
        float sumSq = 0.0f;
        for (size_t k = k0; k <= k1; k++) {
            const float m = std::hypot(scratch_.fftRe[k], scratch_.fftIm[k]) * invScale;
            sumSq += m * m;
            if (m > peakM) {
                peakM = m;
                peakBin = k;
            }
        }
        const float rmsM = std::sqrt(sumSq / static_cast<float>(k1 - k0 + 1u));
        outEnergy[b] = std::log1p((0.65f * peakM + 0.35f * rmsM) * 58.0f);
        outPeakFreqHz[b] = std::max(30.0f, static_cast<float>(peakBin) * binHz);
    }
}

void AudioWaveformRenderer::drawWave(const WaveDesc& w) {
    if (scratch_.dim <= 0 || scratch_.xCount < 2u) return;

    const float freqLog = normalizedFreqLog(w.freqHz);
    const float visualCycles = 1.6f + w.cyclesSlope * freqLog * (0.65f + 0.35f * freqLog);

    float chOffset = 0.0f;
    if (w.channels == 2) {
        chOffset = (w.channel == 0 ? -1.0f : 1.0f) * static_cast<float>(scratch_.dim) * 0.022f;
    } else if (w.channels > 2) {
        const float normIdx = (static_cast<float>(w.channel) / static_cast<float>(w.channels - 1)) * 2.0f - 1.0f;
        chOffset = normIdx * static_cast<float>(scratch_.dim) * 0.055f;
    }
    const float bandOffsetScale = (w.channels > 2) ? w.multiChBandOffsetScale : 0.007f;
    const float bandOffset = (w.numBands > 1u)
            ? ((static_cast<float>(w.bandIdx) - 0.5f * static_cast<float>(w.numBands - 1u)) *
               static_cast<float>(scratch_.dim) * bandOffsetScale)
            : 0.0f;

    const float bandAmpScale = 1.0f - w.highFreqAtten * freqLog;
    const float waveBaseAmp = scratch_.maxVisualAmp * bandAmpScale;
    const bool hasEnv = (w.env != nullptr && w.envCount > 0);
    const float envMaxIdx = hasEnv ? static_cast<float>(w.envCount - 1u) : 0.0f;

    for (size_t i = 0; i < scratch_.xCount; i++) {
        const float u = scratch_.uTable[i];
        const float taper = scratch_.taperTable[i];
        const float envSample = hasEnv
                ? std::clamp(catmullRomSample(w.env, w.envCount, u * envMaxIdx), 0.0f, 1.0f)
                : 0.0f;
        const float amp = (w.constAmp + w.envAmp * envSample) * waveBaseAmp * taper;
        const float centerY = scratch_.baseCenterY + (chOffset + bandOffset) * taper;
        scratch_.ys[i] = centerY - amp * std::sin(kTwoPi * visualCycles * u + w.phase);
    }

    const Rgb col = waveColor(w.channels, w.channel, w.bandIdx, w.numBands);
    const float halfThick = (1.65f - 0.45f * freqLog) * (static_cast<float>(scratch_.dim) / 512.0f) * w.densityScale;
    drawSmoothCurveColumnWise(
            scratch_.coreBuf, scratch_.dim, scratch_.dim, scratch_.xStart, scratch_.ys, halfThick,
            col.r * w.intensity, col.g * w.intensity, col.b * w.intensity);
}

void AudioWaveformRenderer::compositeToRgba(std::vector<uint8_t>& outRgba) {
    const int dim = scratch_.dim;
    if (dim <= 0) return;

    const int halfW = scratch_.halfW;
    const int halfH = scratch_.halfH;
    downsample2xRgbReuse(scratch_.coreBuf, dim, dim, scratch_.halfCore, halfW, halfH);
    gaussianBlurRgbReuse(scratch_.halfCore, halfW, halfH, std::max(1, halfW / 128),
            scratch_.blurTmp, scratch_.blurWork, scratch_.tightGlow);
    gaussianBlurRgbReuse(scratch_.halfCore, halfW, halfH, std::max(3, halfW / 42),
            scratch_.blurTmp, scratch_.blurWork, scratch_.wideGlow);

    const size_t outBytes = static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u;
    if (outRgba.size() != outBytes) {
        outRgba.resize(outBytes);
    }
    std::fill(outRgba.begin(), outRgba.end(), uint8_t{0});

    const auto& toSrgb = linearToSrgbLut();
    const auto& tightGlow = scratch_.tightGlow;
    const auto& wideGlow = scratch_.wideGlow;
    const auto& coreBuf = scratch_.coreBuf;

    for (int y = 0; y < dim; y++) {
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
                outRgba[oIdx + 0] = linearToSrgbByte(emR * invA, toSrgb);
                outRgba[oIdx + 1] = linearToSrgbByte(emG * invA, toSrgb);
                outRgba[oIdx + 2] = linearToSrgbByte(emB * invA, toSrgb);
                outRgba[oIdx + 3] = aByte;
            }
        }
    }
}

std::vector<uint8_t> renderFourierWaveformCardRgba(
        const float* interleavedSamples,
        const size_t sampleCount,
        const int sampleRate,
        const int rawChannels,
        const int dim) {
    if (interleavedSamples == nullptr || sampleCount == 0 || sampleRate <= 0 || rawChannels <= 0 || dim < 64) {
        return {};
    }

    const int channels = std::clamp(rawChannels, 1, kMaxChannels);
    const size_t totalFrames = sampleCount / static_cast<size_t>(channels);
    if (totalFrames < 64) return {};

    const size_t targetWindowFrames = static_cast<size_t>(sampleRate) * 2u;
    const size_t windowFrames = std::min(totalFrames, targetWindowFrames);
    size_t startFrame = 0;
    if (totalFrames > windowFrames) {
        const size_t maxStart = totalFrames - windowFrames;
        const size_t hop = std::max<size_t>(1u, static_cast<size_t>(sampleRate) / 4u);
        for (size_t pos = 0; pos <= maxStart; pos += hop) {
            const size_t end = std::min(totalFrames, pos + hop);
            double sumSq = 0.0;
            size_t count = 0;
            for (size_t f = pos; f < end; f += 4u) {
                for (int c = 0; c < channels; c++) {
                    const float s = interleavedSamples[f * static_cast<size_t>(channels) + static_cast<size_t>(c)];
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

    constexpr size_t kNumSlices = kEnvSlices;
    const auto bands = frequencyBandsForChannels(channels, /*liveProfile=*/false);
    const size_t numBands = bands.size();
    const float binHz = static_cast<float>(sampleRate) / static_cast<float>(kFftSize);

    struct ExtractedSine {
        int channel = 0;
        size_t bandIdx = 0;
        float freqHz = 220.0f;
        float amplitude = 0.5f;
        float phase = 0.0f;
        std::vector<float> env;
    };

    AudioWaveformRenderer renderer(dim);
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
                        ? interleavedSamples[static_cast<size_t>(idx) * static_cast<size_t>(channels) + static_cast<size_t>(ch)]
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
                const auto [k0, k1] = bandBinRange(bands[b], binHz, kHalfFft);
                float peakM = 0.0f;
                for (size_t k = k0; k <= k1; k++) {
                    if (sliceMag[k] > peakM) peakM = sliceMag[k];
                }
                bandEnv[b][s] = std::log1p(peakM * 45.0f);
            }
        }

        for (size_t b = 0; b < numBands; b++) {
            const auto [k0, k1] = bandBinRange(bands[b], binHz, kHalfFft);
            size_t peakBin = k0;
            float peakVal = -1.0f;
            for (size_t k = k0; k <= k1; k++) {
                if (avgMag[k] > peakVal) {
                    peakVal = avgMag[k];
                    peakBin = k;
                }
            }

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

    float maxAmpVal = 0.05f;
    for (const auto& s : sines) maxAmpVal = std::max(maxAmpVal, s.amplitude);
    for (auto& s : sines) {
        const float norm = std::clamp(s.amplitude / maxAmpVal, 0.0f, 1.0f);
        s.amplitude = 0.22f + 0.78f * std::sqrt(norm);
    }

    renderer.beginFrame(dim);
    const float densityScale = std::clamp(8.0f / static_cast<float>(std::max<size_t>(8u, sines.size())), 0.52f, 1.0f);
    for (const ExtractedSine& s : sines) {
        AudioWaveformRenderer::WaveDesc desc;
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

}  // namespace audio_vis
