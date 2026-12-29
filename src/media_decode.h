#pragma once

#include "platform.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <vector>

namespace media {

// Extracts a single scaled RGBA thumbnail frame from a video file completely in-process
// using statically linked FFmpeg (libavformat/libavcodec/libswscale).
// Applies display-matrix rotation (portrait phone videos) and sample aspect ratio.
platform::RgbaBitmap extractVideoThumbnailRgba(
        const std::filesystem::path& videoPath,
        int maxDim,
        int timeoutMs = 6000,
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
