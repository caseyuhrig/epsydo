#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace audio_vis {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kTwoPi = 6.28318530717958647692f;
inline constexpr size_t kFftSize = 2048u;
inline constexpr size_t kHalfFft = kFftSize / 2u;
inline constexpr int kMaxChannels = 16;
inline constexpr size_t kMaxBands = 6u;
inline constexpr size_t kEnvSlices = 24u;

struct FreqBand {
    float lowHz = 0.0f;
    float highHz = 0.0f;
};

struct Rgb {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
};

// Curated neon palettes shared across static thumbnails and live hover previews (1..16 channels).
inline constexpr std::array<Rgb, 4> kLeftPalette = {{
    {0.18f, 0.44f, 1.00f},  // Deep Electric Blue (bass)
    {0.08f, 0.74f, 1.00f},  // Bright Sky Cyan (low-mid)
    {0.14f, 0.96f, 0.90f},  // Luminous Aqua (mid)
    {0.58f, 0.96f, 1.00f},  // Crisp Ice Cyan (treble)
}};

inline constexpr std::array<Rgb, 4> kRightPalette = {{
    {0.64f, 0.26f, 1.00f},  // Electric Violet (bass)
    {1.00f, 0.20f, 0.66f},  // Neon Magenta (low-mid)
    {1.00f, 0.38f, 0.48f},  // Hot Coral Rose (mid)
    {1.00f, 0.68f, 0.30f},  // Warm Neon Amber (treble)
}};

inline constexpr std::array<Rgb, 6> kMonoPalette = {{
    {0.34f, 0.26f, 1.00f},  // Indigo (sub-bass)
    {0.14f, 0.56f, 1.00f},  // Electric Blue (bass)
    {0.08f, 0.86f, 1.00f},  // Vivid Cyan (low-mid)
    {0.20f, 0.98f, 0.78f},  // Neon Mint (mid)
    {0.78f, 0.34f, 1.00f},  // Violet (upper-mid)
    {1.00f, 0.28f, 0.66f},  // Magenta-Rose (treble)
}};

inline constexpr std::array<Rgb, 16> kMultiChPalette = {{
    {0.16f, 0.52f, 1.00f},  // Ch 0 (FL): Electric Blue
    {1.00f, 0.24f, 0.64f},  // Ch 1 (FR): Neon Magenta
    {0.12f, 0.94f, 0.88f},  // Ch 2 (FC): Luminous Aqua
    {1.00f, 0.66f, 0.18f},  // Ch 3 (LFE): Deep Neon Amber
    {0.48f, 0.30f, 1.00f},  // Ch 4 (BL): Electric Violet
    {1.00f, 0.36f, 0.38f},  // Ch 5 (BR): Hot Coral
    {0.14f, 0.82f, 1.00f},  // Ch 6 (SL): Sky Cyan
    {0.30f, 1.00f, 0.58f},  // Ch 7 (SR): Neon Mint
    {0.82f, 0.32f, 1.00f},  // Ch 8 (TFL): Vivid Orchid
    {1.00f, 0.86f, 0.22f},  // Ch 9 (TFR): Electric Gold
    {0.24f, 0.96f, 0.36f},  // Ch 10 (TBL): Laser Emerald
    {1.00f, 0.48f, 0.78f},  // Ch 11 (TBR): Hot Pink
    {0.46f, 0.74f, 1.00f},  // Ch 12: Ice Periwinkle
    {0.74f, 1.00f, 0.28f},  // Ch 13: Chartreuse Lime
    {1.00f, 0.50f, 0.22f},  // Ch 14: Solar Orange
    {0.58f, 0.96f, 1.00f},  // Ch 15: Crisp Ice Cyan
}};

// Shared DSP & color utilities.
std::span<const FreqBand> frequencyBandsForChannels(int channels, bool liveProfile = false);
std::pair<size_t, size_t> bandBinRange(const FreqBand& band, float binHz, size_t halfFft = kHalfFft);
float normalizedFreqLog(float freqHz);
Rgb waveColor(int channels, int channel, size_t bandIdx, size_t numBands);

void fftRadix2(std::vector<float>& re, std::vector<float>& im);
void fillHannWindow(std::vector<float>& out, size_t n);
float catmullRomSample(const float* pts, size_t count, float pos);
float catmullRomSample(const std::vector<float>& pts, float pos);

const std::array<uint8_t, 4097>& linearToSrgbLut();
uint8_t linearToSrgbByte(float lin, const std::array<uint8_t, 4097>& lut);

// Shared glowing FFT sine-wave renderer with reusable scratch buffers so live
// AudioPreviewStream frames perform zero per-frame heap allocations while static
// thumbnails share the exact same curve drawing, glow blur, and HDR tone-mapping.
class AudioWaveformRenderer {
public:
    struct ScratchBuffers {
        int dim = 0;
        int halfW = 0;
        int halfH = 0;
        int xStart = 0;
        size_t xCount = 0;
        float baseCenterY = 0.0f;
        float marginX = 0.0f;
        float spanW = 0.0f;
        float maxVisualAmp = 0.0f;

        std::vector<float> hann;
        std::vector<float> fftRe;
        std::vector<float> fftIm;

        std::vector<float> uTable;
        std::vector<float> taperTable;
        std::vector<float> ys;

        std::vector<float> coreBuf;
        std::vector<float> halfCore;
        std::vector<float> blurTmp;
        std::vector<float> blurWork;
        std::vector<float> tightGlow;
        std::vector<float> wideGlow;
    };

    struct WaveDesc {
        int channels = 1;
        int channel = 0;
        size_t bandIdx = 0;
        size_t numBands = 1;
        float freqHz = 220.0f;
        float phase = 0.0f;
        float constAmp = 0.0f;
        float envAmp = 0.0f;
        const float* env = nullptr;
        size_t envCount = 0;
        float intensity = 1.0f;
        float densityScale = 1.0f;
        float cyclesSlope = 11.5f;
        float highFreqAtten = 0.22f;
        float multiChBandOffsetScale = 0.007f;
    };

    explicit AudioWaveformRenderer(int dim = 0);

    // Preallocates all scratch buffers and bell-taper geometry tables for `dim`.
    // No-op if already configured for the same dimension.
    void configure(int dim);
    int dim() const { return scratch_.dim; }

    // Clears the linear HDR stroke buffer in-place for a new frame (zero allocations).
    void beginFrame(int dim);

    // Runs a Hann-windowed radix-2 FFT into internal scratch buffers (zero allocations).
    void runWindowedFft(const float* samples, size_t count);
    const std::vector<float>& hannWindow() const { return scratch_.hann; }
    const std::vector<float>& fftRe() const { return scratch_.fftRe; }
    const std::vector<float>& fftIm() const { return scratch_.fftIm; }

    // Runs a Hann-windowed FFT on a single channel window and extracts per-band
    // log-compressed energy and peak frequency into caller-supplied arrays (zero allocations).
    void analyzeChannelBands(
            const float* samples,
            size_t count,
            float sampleRate,
            std::span<const FreqBand> bands,
            float* outEnergy,
            float* outPeakFreqHz);

    // Evaluates a bell-tapered sine curve and rasterizes its anti-aliased stroke into coreBuf.
    void drawWave(const WaveDesc& desc);

    // Downsamples coreBuf to half-res, runs tight & wide multi-pass Gaussian glow,
    // applies HDR roll-off and straight-alpha sRGB tone-mapping into `outRgba`.
    void compositeToRgba(std::vector<uint8_t>& outRgba);

private:
    ScratchBuffers scratch_;
};

// Extracts constituent sine waves from an interleaved PCM buffer via windowed FFT and
// composites a glowing dim x dim straight-alpha RGBA waveform card (1..16 channels).
std::vector<uint8_t> renderFourierWaveformCardRgba(
        const float* interleavedSamples,
        size_t sampleCount,
        int sampleRate,
        int channels,
        int dim);

}  // namespace audio_vis
