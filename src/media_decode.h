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

// Decodes up to maxSeconds of audio completely in-process into interleaved float32 PCM [-1, 1]
// using statically linked FFmpeg (libavformat/libavcodec/libswresample).
platform::AudioPcmData extractAudioPcm(
        const std::filesystem::path& audioPath,
        double maxSeconds = 8.0,
        int targetSampleRate = 22050,
        int timeoutMs = 5000,
        const std::function<bool()>& isCancelled = {});

// Streams silent decoded RGBA video frames completely in-process on a background thread
// for hover-to-play video thumbnails (no child processes).
class VideoPreviewStream {
public:
    VideoPreviewStream();
    ~VideoPreviewStream();

    VideoPreviewStream(const VideoPreviewStream&) = delete;
    VideoPreviewStream& operator=(const VideoPreviewStream&) = delete;

    bool start(const std::filesystem::path& videoPath, int frameWidth, int frameHeight, int fps = 24);
    void stop();
    bool isRunning() const;
    bool takeLatestFrame(std::vector<uint8_t>& outRgba, int& outWidth, int& outHeight);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Plays an audio file in-process (Windows waveOut + libav*) while rendering real-time
// audio-synced flowing glowing FFT sine waves (transparent RGBA, smoothly tapered ends)
// on a background thread for hover-to-play audio thumbnails.
class AudioPreviewStream {
public:
    AudioPreviewStream();
    ~AudioPreviewStream();

    AudioPreviewStream(const AudioPreviewStream&) = delete;
    AudioPreviewStream& operator=(const AudioPreviewStream&) = delete;

    bool start(const std::filesystem::path& audioPath, int frameDim = 384, int fps = 30);
    void stop();
    bool isRunning() const;
    bool takeLatestFrame(std::vector<uint8_t>& outRgba, int& outWidth, int& outHeight);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace media
