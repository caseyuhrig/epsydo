#pragma once

#include "platform/platform.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace media {

// Scores an RGBA video frame on how well it works as a movie/video scene thumbnail.
// Strongly penalizes black screens, fades, white-text-on-black title cards, solid/flat logos,
// and blown-out frames; rewards well-exposed, colorful, detailed scenes with localized subjects
// (and slight preference for center-right detail so a top-left mini-poster doesn't cover it).
inline float scoreVideoSceneFrame(const uint8_t* rgba, const int width, const int height) {
    if (rgba == nullptr || width < 16 || height < 16) return -1e6f;

    // Detect & ignore dark letterbox bars (e.g. 2.39:1 cinemascope films) up to 15% top/bottom.
    auto rowMeanLuma = [&](const int y) -> float {
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
        const int step = std::max(1, width / 64);
        double sum = 0.0;
        int n = 0;
        for (int x = 0; x < width; x += step) {
            const size_t o = rowOff + static_cast<size_t>(x) * 4u;
            sum += 0.299 * rgba[o] + 0.587 * rgba[o + 1] + 0.114 * rgba[o + 2];
            n++;
        }
        return n > 0 ? static_cast<float>(sum / n) : 0.0f;
    };

    const int maxBar = (height * 15) / 100;
    int yStart = 0;
    while (yStart < maxBar && rowMeanLuma(yStart) < 16.0f) yStart++;
    int yEnd = height - 1;
    while (yEnd > height - 1 - maxBar && rowMeanLuma(yEnd) < 16.0f) yEnd--;
    if (yEnd - yStart < std::max(16, height / 3)) {
        yStart = 0;
        yEnd = height - 1;
    }

    const int activeH = yEnd - yStart + 1;
    const int stepX = std::max(1, width / 96);
    const int stepY = std::max(1, activeH / 54);

    double lumaSum = 0.0;
    double lumaSqSum = 0.0;
    double satSum = 0.0;
    double edgeSum = 0.0;
    double rightEdgeSum = 0.0;
    int totalCount = 0;
    int rightCount = 0;
    int darkCount = 0;
    int veryDarkCount = 0;
    int brightCount = 0;
    int midtoneCount = 0;
    int skinCount = 0;
    int skinZoneCount = 0;
    int hueBins[12] = {};
    int chromaticCount = 0;

    const int rightStartX = (width * 30) / 100;
    const int skinYEnd = yStart + (activeH * 82) / 100;

    for (int y = yStart; y <= yEnd; y += stepY) {
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(width) * 4u;
        const size_t nextRowOff = static_cast<size_t>(std::min(yEnd, y + stepY)) * static_cast<size_t>(width) * 4u;
        for (int x = 0; x < width; x += stepX) {
            const size_t o = rowOff + static_cast<size_t>(x) * 4u;
            const float r = static_cast<float>(rgba[o + 0]);
            const float g = static_cast<float>(rgba[o + 1]);
            const float b = static_cast<float>(rgba[o + 2]);

            const float luma = 0.299f * r + 0.587f * g + 0.114f * b;
            lumaSum += luma;
            lumaSqSum += static_cast<double>(luma) * static_cast<double>(luma);
            totalCount++;

            if (luma < 26.0f) darkCount++;
            if (luma < 14.0f) veryDarkCount++;
            if (luma > 235.0f) brightCount++;
            if (luma >= 42.0f && luma <= 212.0f) midtoneCount++;

            const float maxC = std::max({r, g, b});
            const float minC = std::min({r, g, b});
            const float chroma = maxC - minC;
            const float sat = (maxC > 1.0f) ? (chroma / maxC) : 0.0f;
            satSum += sat;

            if (chroma > 22.0f && luma > 24.0f && luma < 238.0f) {
                float hue = 0.0f;
                if (maxC == r) hue = std::fmod((g - b) / chroma + 6.0f, 6.0f);
                else if (maxC == g) hue = (b - r) / chroma + 2.0f;
                else hue = (r - g) / chroma + 4.0f;
                const int bin = std::clamp(static_cast<int>(hue * 2.0f), 0, 11);
                hueBins[bin]++;
                chromaticCount++;
            }

            // Local gradient magnitude (detail/sharpness), giving center-right extra weight.
            const int nx = std::min(width - 1, x + stepX);
            const size_t ro = rowOff + static_cast<size_t>(nx) * 4u;
            const size_t bo = nextRowOff + static_cast<size_t>(x) * 4u;
            const float lumaR = 0.299f * rgba[ro] + 0.587f * rgba[ro + 1] + 0.114f * rgba[ro + 2];
            const float lumaB = 0.299f * rgba[bo] + 0.587f * rgba[bo + 1] + 0.114f * rgba[bo + 2];
            const float grad = std::abs(luma - lumaR) + std::abs(luma - lumaB);
            edgeSum += grad;
            if (x >= rightStartX) {
                rightEdgeSum += grad;
                rightCount++;
            }

            // Natural skin-tone detector in YCbCr space within upper/center-right subject zone.
            if (x >= (width * 18) / 100 && y <= skinYEnd) {
                skinZoneCount++;
                const float cb = 128.0f - 0.168736f * r - 0.331264f * g + 0.5f * b;
                const float cr = 128.0f + 0.5f * r - 0.418688f * g - 0.081312f * b;
                if (luma >= 48.0f && luma <= 228.0f &&
                    cb >= 77.0f && cb <= 127.0f &&
                    cr >= 133.0f && cr <= 173.0f &&
                    r > g && r > b && (r - g) >= 8.0f) {
                    skinCount++;
                }
            }
        }
    }

    if (totalCount == 0) return -1e6f;

    const float meanLuma = static_cast<float>(lumaSum / totalCount);
    const float variance = std::max(0.0f, static_cast<float>(lumaSqSum / totalCount - meanLuma * meanLuma));
    const float lumaStd = std::sqrt(variance);
    const float darkFrac = static_cast<float>(darkCount) / static_cast<float>(totalCount);
    const float veryDarkFrac = static_cast<float>(veryDarkCount) / static_cast<float>(totalCount);
    const float brightFrac = static_cast<float>(brightCount) / static_cast<float>(totalCount);
    const float midtoneFrac = static_cast<float>(midtoneCount) / static_cast<float>(totalCount);
    const float meanSat = static_cast<float>(satSum / totalCount);
    const float meanEdge = static_cast<float>(edgeSum / totalCount);
    const float rightEdge = rightCount > 0 ? static_cast<float>(rightEdgeSum / rightCount) : meanEdge;
    const float skinFrac = skinZoneCount > 0 ? static_cast<float>(skinCount) / static_cast<float>(skinZoneCount) : 0.0f;

    // Color diversity (Shannon entropy across 12 hue bins, normalized 0..1).
    float hueEntropy = 0.0f;
    if (chromaticCount > 0) {
        for (int b = 0; b < 12; b++) {
            if (hueBins[b] <= 0) continue;
            const float p = static_cast<float>(hueBins[b]) / static_cast<float>(chromaticCount);
            hueEntropy -= p * std::log2(p);
        }
        hueEntropy /= std::log2(12.0f);
    }

    float score = 0.0f;

    // 1. Exposure score (prefer well-lit scenes with mean luma around 70..165).
    if (meanLuma >= 65.0f && meanLuma <= 165.0f) {
        score += 22.0f;
    } else if (meanLuma < 65.0f) {
        score += 22.0f * std::clamp(meanLuma / 65.0f, 0.0f, 1.0f);
    } else {
        score += 22.0f * std::clamp((255.0f - meanLuma) / 90.0f, 0.0f, 1.0f);
    }

    // 2. Contrast & midtone richness (rejects flat frames & stark white-on-black text cards).
    const float stdScore = std::clamp((lumaStd - 10.0f) / 48.0f, 0.0f, 1.0f) * 20.0f;
    score += stdScore;
    score += std::clamp(midtoneFrac / 0.55f, 0.0f, 1.0f) * 22.0f;

    // 3. Natural color richness & hue diversity (capped so garish studio logos don't dominate).
    score += std::clamp(meanSat / 0.35f, 0.0f, 1.0f) * 10.0f;
    score += hueEntropy * 10.0f;

    // 4. Visual detail / sharpness, with slight preference for center-right subject composition.
    const float clampedEdge = std::clamp((meanEdge - 4.0f) / 34.0f, 0.0f, 1.0f);
    const float clampedRightEdge = std::clamp((rightEdge - 4.0f) / 34.0f, 0.0f, 1.0f);
    score += clampedEdge * 10.0f + clampedRightEdge * 8.0f;

    // 5. Localized person / face skin-tone bonus (peaks at 4%..22%, tapers off for desert/orange walls).
    if (skinFrac >= 0.015f && skinFrac <= 0.42f) {
        float skinBonus = 0.0f;
        if (skinFrac < 0.05f) {
            skinBonus = (skinFrac - 0.015f) / 0.035f;
        } else if (skinFrac <= 0.22f) {
            skinBonus = 1.0f;
        } else {
            skinBonus = 1.0f - (skinFrac - 0.22f) / 0.20f;
        }
        score += std::clamp(skinBonus, 0.0f, 1.0f) * 18.0f;
    }

    // 6. Hard penalties for junk frames (black fade-ins, white flashes, text-on-black cards, flat solids).
    if (veryDarkFrac > 0.55f) score -= (veryDarkFrac - 0.55f) * 140.0f;
    if (darkFrac > 0.72f) score -= (darkFrac - 0.72f) * 110.0f;
    if (brightFrac > 0.70f) score -= (brightFrac - 0.70f) * 120.0f;
    if (lumaStd < 16.0f) score -= (16.0f - lumaStd) * 3.0f;
    // Title/credit card detector: mostly dark with very little midtone gradient.
    if (darkFrac > 0.48f && midtoneFrac < 0.16f) {
        score -= 45.0f;
    }

    return score;
}

// Extracts a single scaled RGBA thumbnail frame from a video file completely in-process
// using statically linked FFmpeg (libavformat/libavcodec/libswscale).
// Applies display-matrix rotation (portrait phone videos) and sample aspect ratio.
platform::RgbaBitmap extractVideoThumbnailRgba(
        const std::filesystem::path& videoPath,
        int maxDim,
        int timeoutMs = 6000,
        const std::function<bool()>& isCancelled = {});

// Samples several keyframes across the body of a movie/video (skipping intros & end credits),
// scores each frame with scoreVideoSceneFrame(), and returns the clearest scene frame.
platform::RgbaBitmap extractBestVideoSceneRgba(
        const std::filesystem::path& videoPath,
        int maxDim,
        int timeoutMs = 5500,
        const std::function<bool()>& isCancelled = {});

enum class EmbeddedArtPreference {
    Landscape,
    Poster,
};

// Extracts embedded cover art / poster / landscape attachment from a video container
// (MP4/M4V/MOV covr attached_pic or MKV image attachments). Returns empty bitmap if none exists.
platform::RgbaBitmap extractVideoCoverArtRgba(
        const std::filesystem::path& videoPath,
        int maxDim,
        EmbeddedArtPreference preference = EmbeddedArtPreference::Poster,
        int timeoutMs = 2500,
        const std::function<bool()>& isCancelled = {});

// Fast header-only probe of a video's display aspect ratio (width / height, accounting for SAR
// and 90/270-degree display-matrix rotation). Returns 0.0f if unavailable.
float probeVideoDisplayAspect(
        const std::filesystem::path& videoPath,
        int timeoutMs = 1500,
        const std::function<bool()>& isCancelled = {});

struct AudioPcmData {
    int sampleRate = 0;
    int channels = 0;  // 1..16 discrete channels
    std::vector<float> samples;  // interleaved float32 samples in [-1, 1]
};

// Decodes up to maxSeconds of audio completely in-process into interleaved float32 PCM [-1, 1]
// using statically linked FFmpeg (libavformat/libavcodec/libswresample).
AudioPcmData extractAudioPcm(
        const std::filesystem::path& audioPath,
        double maxSeconds = 8.0,
        int targetSampleRate = 22050,
        int timeoutMs = 5000,
        const std::function<bool()>& isCancelled = {});

// Common interface for live background preview streams that publish RGBA frames.
class MediaPreviewStream {
public:
    MediaPreviewStream() = default;
    virtual ~MediaPreviewStream();

    MediaPreviewStream(const MediaPreviewStream&) = delete;
    MediaPreviewStream& operator=(const MediaPreviewStream&) = delete;

    virtual void stop() = 0;
    virtual bool isRunning() const = 0;
    virtual bool takeLatestFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH) = 0;
    virtual void setVolume(float /*volume01*/) {}
};

// Streams silent decoded RGBA video frames completely in-process on a background thread
// for hover-to-play video thumbnails (no child processes).
class VideoPreviewStream : public MediaPreviewStream {
public:
    VideoPreviewStream();
    ~VideoPreviewStream() override;

    VideoPreviewStream(const VideoPreviewStream&) = delete;
    VideoPreviewStream& operator=(const VideoPreviewStream&) = delete;

    bool start(const std::filesystem::path& videoPath, int frameWidth, int frameHeight, int fps = 24);
    void stop() override;
    bool isRunning() const override;
    bool takeLatestFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Plays an audio file in-process (Windows waveOut + libav*) while rendering real-time
// audio-synced flowing glowing FFT sine waves (transparent RGBA, smoothly tapered ends)
// on a background thread for hover-to-play audio thumbnails.
class AudioPreviewStream : public MediaPreviewStream {
public:
    AudioPreviewStream();
    ~AudioPreviewStream() override;

    AudioPreviewStream(const AudioPreviewStream&) = delete;
    AudioPreviewStream& operator=(const AudioPreviewStream&) = delete;

    bool start(const std::filesystem::path& audioPath, int frameDim = 384, int fps = 30, float initialVolume01 = 0.20f);
    void stop() override;
    bool isRunning() const override;
    bool takeLatestFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH) override;
    void setVolume(float volume01) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace media
