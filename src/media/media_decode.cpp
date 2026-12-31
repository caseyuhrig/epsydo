#include "media/media_decode.hpp"

#include "media/audio_waveform.hpp"
#include "core/file_utils.hpp"
#include "media/image_io.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#endif

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/channel_layout.h>
#include <libavutil/display.h>
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/mathematics.h>
#include <libavutil/opt.h>
#include <libavutil/pixfmt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

namespace media {
namespace {

void ensureAvLogQuiet() {
    static std::once_flag once;
    std::call_once(once, []() {
        av_log_set_level(AV_LOG_QUIET);
    });
}

std::filesystem::path normalizeLocalPath(const std::filesystem::path& path) {
    if (path.empty()) return {};
    if (path.is_absolute()) return path.lexically_normal();
    std::error_code ec;
    const std::filesystem::path abs = std::filesystem::absolute(path, ec);
    return ec ? path.lexically_normal() : abs.lexically_normal();
}

// Rejects directories and cloud-only (OneDrive/Dropbox) dehydrated placeholders so we never
// trigger blocking cloud downloads during background thumbnailing.
bool isReadableLocalFile(const std::filesystem::path& fullPath) {
    if (fullPath.empty()) return false;
#ifdef _WIN32
    const DWORD attrs = GetFileAttributesW(fullPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
#ifdef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
    if ((attrs & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0) return false;
#endif
#ifdef FILE_ATTRIBUTE_RECALL_ON_OPEN
    if ((attrs & FILE_ATTRIBUTE_RECALL_ON_OPEN) != 0) return false;
#endif
    return true;
#else
    std::error_code ec;
    return std::filesystem::is_regular_file(fullPath, ec) && !ec;
#endif
}

std::string makeFileProtocolUrl(const std::filesystem::path& fullPath) {
    return "file:" + file_utils::utf8FromPath(fullPath);
}

struct InterruptState {
    std::chrono::steady_clock::time_point deadline{};
    bool hasDeadline = false;
    std::function<bool()> isCancelled;
    const std::atomic<bool>* stopFlag = nullptr;

    bool shouldAbort() const {
        if (stopFlag != nullptr && stopFlag->load(std::memory_order_acquire)) return true;
        if (isCancelled && isCancelled()) return true;
        if (hasDeadline && std::chrono::steady_clock::now() >= deadline) return true;
        return false;
    }
};

int avInterruptCallback(void* opaque) {
    const auto* st = static_cast<const InterruptState*>(opaque);
    return (st != nullptr && st->shouldAbort()) ? 1 : 0;
}

struct FormatGuard {
    AVFormatContext* ctx = nullptr;
    FormatGuard() = default;
    FormatGuard(const FormatGuard&) = delete;
    FormatGuard& operator=(const FormatGuard&) = delete;
    ~FormatGuard() {
        if (ctx != nullptr) {
            avformat_close_input(&ctx);
        }
    }
};

struct CodecGuard {
    AVCodecContext* ctx = nullptr;
    CodecGuard() = default;
    CodecGuard(const CodecGuard&) = delete;
    CodecGuard& operator=(const CodecGuard&) = delete;
    ~CodecGuard() {
        if (ctx != nullptr) {
            avcodec_free_context(&ctx);
        }
    }
};

struct FrameGuard {
    AVFrame* frame = nullptr;
    FrameGuard() : frame(av_frame_alloc()) {}
    FrameGuard(const FrameGuard&) = delete;
    FrameGuard& operator=(const FrameGuard&) = delete;
    ~FrameGuard() {
        if (frame != nullptr) {
            av_frame_free(&frame);
        }
    }
};

struct PacketGuard {
    AVPacket* pkt = nullptr;
    PacketGuard() : pkt(av_packet_alloc()) {}
    PacketGuard(const PacketGuard&) = delete;
    PacketGuard& operator=(const PacketGuard&) = delete;
    ~PacketGuard() {
        if (pkt != nullptr) {
            av_packet_free(&pkt);
        }
    }
};

struct SwsGuard {
    SwsContext* ctx = nullptr;
    SwsGuard() = default;
    SwsGuard(const SwsGuard&) = delete;
    SwsGuard& operator=(const SwsGuard&) = delete;
    ~SwsGuard() {
        if (ctx != nullptr) {
            sws_freeContext(ctx);
        }
    }
};

struct SwrGuard {
    SwrContext* ctx = nullptr;
    SwrGuard() = default;
    SwrGuard(const SwrGuard&) = delete;
    SwrGuard& operator=(const SwrGuard&) = delete;
    ~SwrGuard() {
        if (ctx != nullptr) {
            swr_free(&ctx);
        }
    }
};

struct ChannelLayoutGuard {
    AVChannelLayout layout{};
    ChannelLayoutGuard() = default;
    ChannelLayoutGuard(const ChannelLayoutGuard&) = delete;
    ChannelLayoutGuard& operator=(const ChannelLayoutGuard&) = delete;
    ~ChannelLayoutGuard() {
        av_channel_layout_uninit(&layout);
    }
};

#ifdef _WIN32
struct UniqueWinHandle {
    HANDLE handle = nullptr;

    UniqueWinHandle() = default;
    explicit UniqueWinHandle(HANDLE h) noexcept : handle(h) {}
    UniqueWinHandle(const UniqueWinHandle&) = delete;
    UniqueWinHandle& operator=(const UniqueWinHandle&) = delete;
    UniqueWinHandle(UniqueWinHandle&& other) noexcept : handle(other.release()) {}
    UniqueWinHandle& operator=(UniqueWinHandle&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }
    ~UniqueWinHandle() {
        reset();
    }

    HANDLE get() const noexcept { return handle; }
    explicit operator bool() const noexcept {
        return handle != nullptr && handle != INVALID_HANDLE_VALUE;
    }

    HANDLE release() noexcept {
        HANDLE h = handle;
        handle = nullptr;
        return h;
    }

    void reset(HANDLE h = nullptr) noexcept {
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
        handle = h;
    }
};
#endif

// Finds the best real video stream, avoiding embedded cover-art streams when a real video stream exists.
int findBestVideoStreamIndex(AVFormatContext* fmtCtx) {
    if (fmtCtx == nullptr) return -1;
    int best = -1;
    int bestScore = -1;
    for (unsigned int i = 0; i < fmtCtx->nb_streams; i++) {
        const AVStream* st = fmtCtx->streams[i];
        if (st == nullptr || st->codecpar == nullptr) continue;
        if (st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) continue;
        if (st->codecpar->width <= 0 || st->codecpar->height <= 0) continue;
        const bool isAttachedPic = (st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0;
        const bool isDefault = (st->disposition & AV_DISPOSITION_DEFAULT) != 0;
        const int score = (isAttachedPic ? 0 : 10) + (isDefault ? 2 : 0);
        if (score > bestScore) {
            bestScore = score;
            best = static_cast<int>(i);
        }
    }
    if (best >= 0) return best;
    return av_find_best_stream(fmtCtx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
}

// Returns clockwise rotation in {0, 90, 180, 270} needed to display the frame upright.
int getClockwiseRotationDegrees(const AVStream* stream, const AVFrame* frame) {
    const int32_t* matrix = nullptr;
    if (frame != nullptr) {
        if (const AVFrameSideData* fsd = av_frame_get_side_data(frame, AV_FRAME_DATA_DISPLAYMATRIX);
            fsd != nullptr && fsd->size >= static_cast<size_t>(9 * sizeof(int32_t))) {
            matrix = reinterpret_cast<const int32_t*>(fsd->data);
        }
    }
    if (matrix == nullptr && stream != nullptr && stream->codecpar != nullptr) {
#if LIBAVCODEC_VERSION_MAJOR >= 61 || (LIBAVCODEC_VERSION_MAJOR == 60 && LIBAVCODEC_VERSION_MINOR >= 31)
        if (const AVPacketSideData* sd = av_packet_side_data_get(
                    stream->codecpar->coded_side_data,
                    stream->codecpar->nb_coded_side_data,
                    AV_PKT_DATA_DISPLAYMATRIX);
            sd != nullptr && sd->size >= static_cast<size_t>(9 * sizeof(int32_t))) {
            matrix = reinterpret_cast<const int32_t*>(sd->data);
        }
#endif
    }
    if (matrix == nullptr) return 0;
    const double cw = -av_display_rotation_get(matrix);
    if (!std::isfinite(cw)) return 0;
    int deg = static_cast<int>(std::lround(cw / 90.0)) * 90;
    deg = ((deg % 360) + 360) % 360;
    return deg;
}

// Normalizes deprecated YUVJ* formats to their base YUV* format and detects full-range color.
AVPixelFormat normalizePixFmt(const AVPixelFormat fmt, bool& isFullRange) {
    switch (fmt) {
        case AV_PIX_FMT_YUVJ420P: isFullRange = true; return AV_PIX_FMT_YUV420P;
        case AV_PIX_FMT_YUVJ422P: isFullRange = true; return AV_PIX_FMT_YUV422P;
        case AV_PIX_FMT_YUVJ444P: isFullRange = true; return AV_PIX_FMT_YUV444P;
        case AV_PIX_FMT_YUVJ440P: isFullRange = true; return AV_PIX_FMT_YUV440P;
        case AV_PIX_FMT_YUVJ411P: isFullRange = true; return AV_PIX_FMT_YUV411P;
        default: return fmt;
    }
}

int swsColorspaceFromAv(const AVColorSpace cs) {
    switch (cs) {
        case AVCOL_SPC_BT709: return SWS_CS_ITU709;
        case AVCOL_SPC_FCC: return SWS_CS_FCC;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M: return SWS_CS_ITU601;
        case AVCOL_SPC_SMPTE240M: return SWS_CS_SMPTE240M;
        case AVCOL_SPC_BT2020_NCL:
        case AVCOL_SPC_BT2020_CL: return SWS_CS_BT2020;
        default: return SWS_CS_DEFAULT;
    }
}

void rotateRgbaClockwise(
        const uint8_t* src, const int srcW, const int srcH,
        const int cwDeg,
        std::vector<uint8_t>& dst, int& dstW, int& dstH) {
    if (cwDeg == 90) {
        dstW = srcH;
        dstH = srcW;
        dst.resize(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u);
        for (int y = 0; y < srcH; y++) {
            const int dx = dstW - 1 - y;
            for (int x = 0; x < srcW; x++) {
                const int dy = x;
                const size_t si = (static_cast<size_t>(y) * static_cast<size_t>(srcW) + static_cast<size_t>(x)) * 4u;
                const size_t di = (static_cast<size_t>(dy) * static_cast<size_t>(dstW) + static_cast<size_t>(dx)) * 4u;
                std::memcpy(dst.data() + di, src + si, 4u);
            }
        }
    } else if (cwDeg == 180) {
        dstW = srcW;
        dstH = srcH;
        dst.resize(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u);
        for (int y = 0; y < srcH; y++) {
            const int dy = srcH - 1 - y;
            for (int x = 0; x < srcW; x++) {
                const int dx = srcW - 1 - x;
                const size_t si = (static_cast<size_t>(y) * static_cast<size_t>(srcW) + static_cast<size_t>(x)) * 4u;
                const size_t di = (static_cast<size_t>(dy) * static_cast<size_t>(dstW) + static_cast<size_t>(dx)) * 4u;
                std::memcpy(dst.data() + di, src + si, 4u);
            }
        }
    } else if (cwDeg == 270) {
        dstW = srcH;
        dstH = srcW;
        dst.resize(static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u);
        for (int y = 0; y < srcH; y++) {
            const int dx = y;
            for (int x = 0; x < srcW; x++) {
                const int dy = dstH - 1 - x;
                const size_t si = (static_cast<size_t>(y) * static_cast<size_t>(srcW) + static_cast<size_t>(x)) * 4u;
                const size_t di = (static_cast<size_t>(dy) * static_cast<size_t>(dstW) + static_cast<size_t>(dx)) * 4u;
                std::memcpy(dst.data() + di, src + si, 4u);
            }
        }
    } else {
        dstW = srcW;
        dstH = srcH;
        const size_t bytes = static_cast<size_t>(srcW) * static_cast<size_t>(srcH) * 4u;
        dst.resize(bytes);
        std::memcpy(dst.data(), src, bytes);
    }
}

// Computes aspect-preserving fitted dimensions inside (boxW, boxH) with optional upscaling cap.
void computeFitDims(
        const int srcW, const int srcH, const AVRational sar,
        const int boxW, const int boxH, const bool allowUpscale,
        int& outW, int& outH) {
    double dispW = static_cast<double>(std::max(1, srcW));
    const double dispH = static_cast<double>(std::max(1, srcH));
    if (sar.num > 0 && sar.den > 0 && sar.num != sar.den) {
        dispW *= static_cast<double>(sar.num) / static_cast<double>(sar.den);
    }
    double scale = std::min(static_cast<double>(boxW) / dispW, static_cast<double>(boxH) / dispH);
    if (!allowUpscale) {
        scale = std::min(1.0, scale);
    }
    outW = std::clamp(static_cast<int>(std::lround(dispW * scale)), 1, boxW);
    outH = std::clamp(static_cast<int>(std::lround(dispH * scale)), 1, boxH);
}

// Scales an AVFrame into a tightly packed RGBA vector of (dstW x dstH), updating cached SwsContext.
bool scaleFrameToRgba(
        const AVFrame* frame,
        const int dstW, const int dstH,
        SwsGuard& sws,
        int& cachedSrcW, int& cachedSrcH, AVPixelFormat& cachedSrcFmt,
        int& cachedDstW, int& cachedDstH,
        std::vector<uint8_t>& outRgba) {
    if (frame == nullptr || frame->width <= 0 || frame->height <= 0 || dstW <= 0 || dstH <= 0) {
        return false;
    }
    bool fullRange = (frame->color_range == AVCOL_RANGE_JPEG);
    const AVPixelFormat srcFmt = normalizePixFmt(static_cast<AVPixelFormat>(frame->format), fullRange);
    if (srcFmt == AV_PIX_FMT_NONE) return false;

    if (sws.ctx == nullptr ||
        cachedSrcW != frame->width || cachedSrcH != frame->height || cachedSrcFmt != srcFmt ||
        cachedDstW != dstW || cachedDstH != dstH) {
        if (sws.ctx != nullptr) {
            sws_freeContext(sws.ctx);
            sws.ctx = nullptr;
        }
        sws.ctx = sws_getContext(
                frame->width, frame->height, srcFmt,
                dstW, dstH, AV_PIX_FMT_RGBA,
                SWS_AREA, nullptr, nullptr, nullptr);
        if (sws.ctx == nullptr) return false;

        const int cs = swsColorspaceFromAv(frame->colorspace);
        const int* invTable = sws_getCoefficients(cs);
        const int* table = sws_getCoefficients(SWS_CS_DEFAULT);
        sws_setColorspaceDetails(
                sws.ctx, invTable, fullRange ? 1 : 0,
                table, 1,
                0, 1 << 16, 1 << 16);

        cachedSrcW = frame->width;
        cachedSrcH = frame->height;
        cachedSrcFmt = srcFmt;
        cachedDstW = dstW;
        cachedDstH = dstH;
    }

    const size_t outBytes = static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u;
    if (outRgba.size() != outBytes) {
        outRgba.resize(outBytes);
    }
    uint8_t* dstData[4] = { outRgba.data(), nullptr, nullptr, nullptr };
    int dstLinesize[4] = { dstW * 4, 0, 0, 0 };
    const int rows = sws_scale(sws.ctx, frame->data, frame->linesize, 0, frame->height, dstData, dstLinesize);
    return rows > 0;
}

bool openInputWithInterrupt(
        FormatGuard& fmt,
        const std::string& url,
        InterruptState& interrupt,
        const int64_t maxAnalyzeUs,
        const int64_t probeSizeBytes) {
    fmt.ctx = avformat_alloc_context();
    if (fmt.ctx == nullptr) return false;
    fmt.ctx->interrupt_callback.callback = avInterruptCallback;
    fmt.ctx->interrupt_callback.opaque = &interrupt;
    fmt.ctx->max_analyze_duration = maxAnalyzeUs;
    fmt.ctx->probesize = probeSizeBytes;

    if (avformat_open_input(&fmt.ctx, url.c_str(), nullptr, nullptr) < 0) {
        // avformat_open_input frees fmt.ctx on failure and nulls it out.
        return false;
    }
    if (interrupt.shouldAbort()) return false;
    if (avformat_find_stream_info(fmt.ctx, nullptr) < 0) {
        return false;
    }
    return !interrupt.shouldAbort();
}

// Non-copyable RAII helper consolidating FFmpeg input open, stream selection, decoder open,
// and discarding of non-selected streams.
struct AvDecoderSession {
    // Declared before fmt so interrupt_callback.opaque remains valid until after avformat_close_input.
    InterruptState interrupt;
    FormatGuard fmt;
    CodecGuard codec;
    AVStream* stream = nullptr;
    int streamIndex = -1;

    AvDecoderSession() = default;
    AvDecoderSession(const AvDecoderSession&) = delete;
    AvDecoderSession& operator=(const AvDecoderSession&) = delete;
    AvDecoderSession(AvDecoderSession&&) = delete;
    AvDecoderSession& operator=(AvDecoderSession&&) = delete;

    bool open(
            const std::filesystem::path& path,
            const AVMediaType mediaType,
            const int timeoutMs = 0,
            const std::function<bool()>& isCancelled = {},
            const int threadCount = 1,
            const std::atomic<bool>* stopFlag = nullptr) {
        close();

        interrupt = InterruptState{};
        if (timeoutMs > 0) {
            interrupt.hasDeadline = true;
            interrupt.deadline = std::chrono::steady_clock::now() +
                    std::chrono::milliseconds(std::clamp(timeoutMs, 500, 30000));
        }
        interrupt.isCancelled = isCancelled;
        interrupt.stopFlag = stopFlag;

        if (interrupt.shouldAbort()) {
            return false;
        }

        const int64_t probeSizeBytes = (mediaType == AVMEDIA_TYPE_VIDEO)
                ? (2 * 1024 * 1024)
                : (1024 * 1024);
        if (!openInputWithInterrupt(fmt, makeFileProtocolUrl(path), interrupt, 2 * AV_TIME_BASE, probeSizeBytes)) {
            close();
            return false;
        }

        const int idx = (mediaType == AVMEDIA_TYPE_VIDEO)
                ? findBestVideoStreamIndex(fmt.ctx)
                : av_find_best_stream(fmt.ctx, mediaType, -1, -1, nullptr, 0);
        if (idx < 0) {
            close();
            return false;
        }

        AVStream* st = fmt.ctx->streams[idx];
        if (st == nullptr || st->codecpar == nullptr) {
            close();
            return false;
        }

        const AVCodec* decoder = avcodec_find_decoder(st->codecpar->codec_id);
        if (decoder == nullptr) {
            const char* kindLabel = (mediaType == AVMEDIA_TYPE_VIDEO) ? "video" : "audio";
            std::fprintf(stderr, "epsydo: unsupported %s codec '%s' in %s\n",
                    kindLabel,
                    avcodec_get_name(st->codecpar->codec_id),
                    file_utils::utf8FromPath(path).c_str());
            close();
            return false;
        }

        codec.ctx = avcodec_alloc_context3(decoder);
        if (codec.ctx == nullptr ||
            avcodec_parameters_to_context(codec.ctx, st->codecpar) < 0) {
            close();
            return false;
        }
        codec.ctx->thread_count = std::max(1, threadCount);
        if (mediaType == AVMEDIA_TYPE_VIDEO) {
            codec.ctx->flags2 |= AV_CODEC_FLAG2_FAST;
        }
        if (avcodec_open2(codec.ctx, decoder, nullptr) < 0) {
            close();
            return false;
        }

        // Disable non-selected streams so av_read_frame skips unnecessary demuxing.
        for (unsigned int i = 0; i < fmt.ctx->nb_streams; i++) {
            if (static_cast<int>(i) != idx && fmt.ctx->streams[i] != nullptr) {
                fmt.ctx->streams[i]->discard = AVDISCARD_ALL;
            }
        }

        stream = st;
        streamIndex = idx;
        return true;
    }

    void close() {
        stream = nullptr;
        streamIndex = -1;
        if (codec.ctx != nullptr) {
            avcodec_free_context(&codec.ctx);
        }
        if (fmt.ctx != nullptr) {
            avformat_close_input(&fmt.ctx);
        }
    }

    bool shouldAbort() const {
        return interrupt.shouldAbort();
    }
};

// Shared synchronization, pacing, and single-slot RGBA frame mailbox for preview streams.
struct PreviewMailbox {
    std::mutex paceMutex;
    std::condition_variable paceCv;
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> running{false};

    std::mutex frameMutex;
    std::vector<uint8_t> latestFrame;
    int frameW = 0;
    int frameH = 0;
    bool hasNewFrame = false;

    void resetForStart() {
        stopRequested.store(false, std::memory_order_release);
        running.store(true, std::memory_order_release);
    }

    void markStopped() {
        running.store(false, std::memory_order_release);
    }

    bool isStopRequested() const {
        return stopRequested.load(std::memory_order_acquire);
    }

    bool isRunning() const {
        return running.load(std::memory_order_acquire);
    }

    void requestStop() {
        {
            const std::lock_guard<std::mutex> lock(paceMutex);
            stopRequested.store(true, std::memory_order_release);
        }
        paceCv.notify_all();
    }

    void clearFrame() {
        const std::lock_guard<std::mutex> lock(frameMutex);
        latestFrame.clear();
        latestFrame.shrink_to_fit();
        frameW = 0;
        frameH = 0;
        hasNewFrame = false;
    }

    void publishFrame(const uint8_t* rgba, const size_t bytes, const int width, const int height) {
        const std::lock_guard<std::mutex> lock(frameMutex);
        if (latestFrame.size() != bytes) {
            latestFrame.resize(bytes);
        }
        if (bytes > 0) {
            std::memcpy(latestFrame.data(), rgba, bytes);
        }
        frameW = width;
        frameH = height;
        hasNewFrame = true;
    }

    bool takeLatestFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH) {
        const std::lock_guard<std::mutex> lock(frameMutex);
        if (!hasNewFrame || latestFrame.empty() || frameW <= 0 || frameH <= 0) {
            return false;
        }
        outRgba.swap(latestFrame);
        outW = frameW;
        outH = frameH;
        hasNewFrame = false;
        return true;
    }

    bool waitPacedUntil(const std::chrono::steady_clock::time_point target) {
        if (std::chrono::steady_clock::now() < target) {
            std::unique_lock<std::mutex> lk(paceMutex);
            paceCv.wait_until(lk, target, [this]() {
                return stopRequested.load(std::memory_order_acquire);
            });
        }
        return !stopRequested.load(std::memory_order_acquire);
    }

    bool waitPacedFor(const std::chrono::steady_clock::duration dur) {
        return waitPacedUntil(std::chrono::steady_clock::now() + dur);
    }
};

}  // namespace

platform::RgbaBitmap extractVideoThumbnailRgba(
        const std::filesystem::path& videoPath,
        const int maxDim,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    platform::RgbaBitmap out;
    try {
        if (videoPath.empty() || maxDim <= 0) return out;
        if (isCancelled && isCancelled()) return out;

        ensureAvLogQuiet();
        const std::filesystem::path fullVideo = normalizeLocalPath(videoPath);
        if (!isReadableLocalFile(fullVideo)) return out;

        const int clampedDim = std::clamp(maxDim, 64, 1024);
        AvDecoderSession session;
        if (!session.open(
                fullVideo,
                AVMEDIA_TYPE_VIDEO,
                std::clamp(timeoutMs, 500, 30000),
                isCancelled,
                /*threadCount=*/2)) {
            return out;
        }

        PacketGuard pkt;
        FrameGuard frame;
        if (pkt.pkt == nullptr || frame.frame == nullptr) return out;

        auto decodeOneFrame = [&](const int maxPackets) -> bool {
            int packetsRead = 0;
            while (packetsRead < maxPackets && !session.shouldAbort()) {
                const int r = av_read_frame(session.fmt.ctx, pkt.pkt);
                if (r < 0) break;
                if (pkt.pkt->stream_index != session.streamIndex) {
                    av_packet_unref(pkt.pkt);
                    continue;
                }
                packetsRead++;
                const int sendRes = avcodec_send_packet(session.codec.ctx, pkt.pkt);
                av_packet_unref(pkt.pkt);
                if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) {
                    continue;
                }
                const int recvRes = avcodec_receive_frame(session.codec.ctx, frame.frame);
                if (recvRes == 0 && frame.frame->width > 0 && frame.frame->height > 0) {
                    return true;
                }
            }
            if (session.shouldAbort()) return false;
            // Flush decoder in case a short clip buffered its only frame.
            avcodec_send_packet(session.codec.ctx, nullptr);
            return avcodec_receive_frame(session.codec.ctx, frame.frame) == 0 &&
                   frame.frame->width > 0 && frame.frame->height > 0;
        };

        bool gotFrame = false;
        // Seek to ~1.0s (or 25% into very short clips) so thumbnails skip initial black fade-ins.
        int64_t seekTargetUs = AV_TIME_BASE;
        if (session.fmt.ctx->duration > 0 && session.fmt.ctx->duration < 4 * AV_TIME_BASE) {
            seekTargetUs = session.fmt.ctx->duration / 4;
        }
        if (seekTargetUs > 0) {
            const int64_t startTs = (session.fmt.ctx->start_time != AV_NOPTS_VALUE) ? session.fmt.ctx->start_time : 0;
            if (av_seek_frame(session.fmt.ctx, -1, startTs + seekTargetUs, AVSEEK_FLAG_BACKWARD) >= 0) {
                avcodec_flush_buffers(session.codec.ctx);
                gotFrame = decodeOneFrame(120);
            }
        }
        if (!gotFrame && !session.shouldAbort()) {
            const int64_t startTs = (session.fmt.ctx->start_time != AV_NOPTS_VALUE) ? session.fmt.ctx->start_time : 0;
            av_seek_frame(session.fmt.ctx, -1, startTs, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(session.codec.ctx);
            gotFrame = decodeOneFrame(120);
        }
        if (!gotFrame || session.shouldAbort()) return out;

        const int cwDeg = getClockwiseRotationDegrees(session.stream, frame.frame);
        const AVRational sar = (frame.frame->sample_aspect_ratio.num > 0 && frame.frame->sample_aspect_ratio.den > 0)
                ? frame.frame->sample_aspect_ratio
                : session.stream->sample_aspect_ratio;
        int scaledW = 0, scaledH = 0;
        computeFitDims(frame.frame->width, frame.frame->height, sar, clampedDim, clampedDim, false, scaledW, scaledH);

        SwsGuard sws;
        int cSw = 0, cSh = 0, cDw = 0, cDh = 0;
        AVPixelFormat cFmt = AV_PIX_FMT_NONE;
        std::vector<uint8_t> rgba;
        if (!scaleFrameToRgba(frame.frame, scaledW, scaledH, sws, cSw, cSh, cFmt, cDw, cDh, rgba)) {
            return out;
        }

        if (cwDeg != 0) {
            std::vector<uint8_t> rotated;
            int rotW = 0, rotH = 0;
            rotateRgbaClockwise(rgba.data(), scaledW, scaledH, cwDeg, rotated, rotW, rotH);
            out.width = rotW;
            out.height = rotH;
            out.rgba = std::move(rotated);
        } else {
            out.width = scaledW;
            out.height = scaledH;
            out.rgba = std::move(rgba);
        }
        out.isThumbnail = true;
        return out;
    } catch (...) {
        return {};
    }
}

platform::RgbaBitmap extractBestVideoSceneRgba(
        const std::filesystem::path& videoPath,
        const int maxDim,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    platform::RgbaBitmap best;
    try {
        if (videoPath.empty() || maxDim <= 0) return best;
        if (isCancelled && isCancelled()) return best;

        ensureAvLogQuiet();
        const std::filesystem::path fullVideo = normalizeLocalPath(videoPath);
        if (!isReadableLocalFile(fullVideo)) return best;

        const int clampedDim = std::clamp(maxDim, 64, 1024);
        const int clampedTimeout = std::clamp(timeoutMs, 1000, 30000);
        const auto startedAt = std::chrono::steady_clock::now();

        AvDecoderSession session;
        if (!session.open(
                fullVideo,
                AVMEDIA_TYPE_VIDEO,
                clampedTimeout,
                isCancelled,
                /*threadCount=*/4)) {
            return best;
        }

        PacketGuard pkt;
        FrameGuard frame;
        if (pkt.pkt == nullptr || frame.frame == nullptr) return best;

        auto decodeOneFrame = [&](const int maxPackets) -> bool {
            int packetsRead = 0;
            while (packetsRead < maxPackets && !session.shouldAbort()) {
                const int r = av_read_frame(session.fmt.ctx, pkt.pkt);
                if (r < 0) break;
                if (pkt.pkt->stream_index != session.streamIndex) {
                    av_packet_unref(pkt.pkt);
                    continue;
                }
                packetsRead++;
                const int sendRes = avcodec_send_packet(session.codec.ctx, pkt.pkt);
                av_packet_unref(pkt.pkt);
                if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) {
                    continue;
                }
                const int recvRes = avcodec_receive_frame(session.codec.ctx, frame.frame);
                if (recvRes == 0 && frame.frame->width > 0 && frame.frame->height > 0) {
                    return true;
                }
            }
            if (session.shouldAbort()) return false;
            avcodec_send_packet(session.codec.ctx, nullptr);
            return avcodec_receive_frame(session.codec.ctx, frame.frame) == 0 &&
                   frame.frame->width > 0 && frame.frame->height > 0;
        };

        const int64_t durationUs = session.fmt.ctx->duration;
        const int64_t startTs = (session.fmt.ctx->start_time != AV_NOPTS_VALUE) ? session.fmt.ctx->start_time : 0;

        // Sample keyframes across the body of the movie/video, skipping studio logos, intros, and end credits.
        std::vector<int64_t> targetsUs;
        if (durationUs >= 90LL * AV_TIME_BASE) {
            constexpr double kFracs[] = {0.14, 0.27, 0.41, 0.55, 0.69};
            for (double f : kFracs) {
                targetsUs.push_back(static_cast<int64_t>(static_cast<double>(durationUs) * f));
            }
        } else if (durationUs >= 15LL * AV_TIME_BASE) {
            constexpr double kFracs[] = {0.18, 0.44, 0.68};
            for (double f : kFracs) {
                targetsUs.push_back(static_cast<int64_t>(static_cast<double>(durationUs) * f));
            }
        } else if (durationUs > 0) {
            targetsUs.push_back(durationUs / 3);
        } else {
            targetsUs.push_back(AV_TIME_BASE);
        }

        SwsGuard sws;
        int cSw = 0, cSh = 0, cDw = 0, cDh = 0;
        AVPixelFormat cFmt = AV_PIX_FMT_NONE;
        std::vector<uint8_t> rgbaScratch;

        float bestScore = -1e9f;
        int evaluated = 0;

        for (const int64_t seekUs : targetsUs) {
            if (session.shouldAbort()) break;
            // On very heavy 4K AV1 files, return early once we have a strong scene after >= 2 samples
            // if more than half the timeout budget has elapsed.
            if (evaluated >= 2 && bestScore >= 58.0f) {
                const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - startedAt).count();
                if (elapsedMs >= std::min(2400, clampedTimeout / 2)) {
                    break;
                }
            }

            if (av_seek_frame(session.fmt.ctx, -1, startTs + seekUs, AVSEEK_FLAG_BACKWARD) < 0) {
                continue;
            }
            avcodec_flush_buffers(session.codec.ctx);
            if (!decodeOneFrame(140) || session.shouldAbort()) {
                continue;
            }

            const int cwDeg = getClockwiseRotationDegrees(session.stream, frame.frame);
            const AVRational sar = (frame.frame->sample_aspect_ratio.num > 0 && frame.frame->sample_aspect_ratio.den > 0)
                    ? frame.frame->sample_aspect_ratio
                    : session.stream->sample_aspect_ratio;
            int scaledW = 0, scaledH = 0;
            computeFitDims(frame.frame->width, frame.frame->height, sar, clampedDim, clampedDim, false, scaledW, scaledH);

            if (!scaleFrameToRgba(frame.frame, scaledW, scaledH, sws, cSw, cSh, cFmt, cDw, cDh, rgbaScratch)) {
                continue;
            }

            platform::RgbaBitmap candidate;
            if (cwDeg != 0) {
                std::vector<uint8_t> rotated;
                int rotW = 0, rotH = 0;
                rotateRgbaClockwise(rgbaScratch.data(), scaledW, scaledH, cwDeg, rotated, rotW, rotH);
                candidate.width = rotW;
                candidate.height = rotH;
                candidate.rgba = std::move(rotated);
            } else {
                candidate.width = scaledW;
                candidate.height = scaledH;
                candidate.rgba = rgbaScratch;
            }
            candidate.isThumbnail = true;

            const float sc = scoreVideoSceneFrame(candidate.rgba.data(), candidate.width, candidate.height);
            evaluated++;
            if (sc > bestScore || best.rgba.empty()) {
                bestScore = sc;
                best = std::move(candidate);
            }
        }

        // Fallback to start of stream if seeking failed completely.
        if (best.rgba.empty() && !session.shouldAbort()) {
            av_seek_frame(session.fmt.ctx, -1, startTs, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(session.codec.ctx);
            if (decodeOneFrame(140) && !session.shouldAbort()) {
                const int cwDeg = getClockwiseRotationDegrees(session.stream, frame.frame);
                const AVRational sar = (frame.frame->sample_aspect_ratio.num > 0 && frame.frame->sample_aspect_ratio.den > 0)
                        ? frame.frame->sample_aspect_ratio
                        : session.stream->sample_aspect_ratio;
                int scaledW = 0, scaledH = 0;
                computeFitDims(frame.frame->width, frame.frame->height, sar, clampedDim, clampedDim, false, scaledW, scaledH);
                if (scaleFrameToRgba(frame.frame, scaledW, scaledH, sws, cSw, cSh, cFmt, cDw, cDh, rgbaScratch)) {
                    if (cwDeg != 0) {
                        std::vector<uint8_t> rotated;
                        int rotW = 0, rotH = 0;
                        rotateRgbaClockwise(rgbaScratch.data(), scaledW, scaledH, cwDeg, rotated, rotW, rotH);
                        best.width = rotW;
                        best.height = rotH;
                        best.rgba = std::move(rotated);
                    } else {
                        best.width = scaledW;
                        best.height = scaledH;
                        best.rgba = std::move(rgbaScratch);
                    }
                    best.isThumbnail = true;
                }
            }
        }
        return best;
    } catch (...) {
        return best;
    }
}

platform::RgbaBitmap extractVideoCoverArtRgba(
        const std::filesystem::path& videoPath,
        const int maxDim,
        const EmbeddedArtPreference preference,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    platform::RgbaBitmap out;
    try {
        if (videoPath.empty() || maxDim <= 0) return out;
        if (isCancelled && isCancelled()) return out;

        ensureAvLogQuiet();
        const std::filesystem::path fullVideo = normalizeLocalPath(videoPath);
        if (!isReadableLocalFile(fullVideo)) return out;

        FormatGuard fmt;
        fmt.ctx = avformat_alloc_context();
        if (fmt.ctx == nullptr) return out;

        InterruptState interrupt;
        interrupt.hasDeadline = true;
        interrupt.deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(std::clamp(timeoutMs, 500, 10000));
        interrupt.isCancelled = isCancelled;
        fmt.ctx->interrupt_callback.callback = avInterruptCallback;
        fmt.ctx->interrupt_callback.opaque = &interrupt;

        const std::string url = makeFileProtocolUrl(fullVideo);
        if (avformat_open_input(&fmt.ctx, url.c_str(), nullptr, nullptr) < 0 || fmt.ctx == nullptr) {
            return out;
        }
        if (interrupt.shouldAbort()) return out;

        // Avoid expensive packet probing — embedded cover art / MKV attachments live in container headers.
        fmt.ctx->probesize = std::min<int64_t>(fmt.ctx->probesize, 256 * 1024);
        fmt.ctx->max_analyze_duration = std::min<int64_t>(fmt.ctx->max_analyze_duration, AV_TIME_BASE / 4);
        avformat_find_stream_info(fmt.ctx, nullptr);
        if (interrupt.shouldAbort()) return out;

        struct Candidate {
            const uint8_t* data = nullptr;
            size_t size = 0;
            int score = 0;
        };

        auto lowerStr = [](const char* s) -> std::string {
            if (s == nullptr) return {};
            std::string r(s);
            for (char& c : r) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            }
            return r;
        };

        std::vector<Candidate> candidates;
        for (unsigned int i = 0; i < fmt.ctx->nb_streams; i++) {
            AVStream* st = fmt.ctx->streams[i];
            if (st == nullptr || st->codecpar == nullptr) continue;

            const AVDictionaryEntry* fnEntry = av_dict_get(st->metadata, "filename", nullptr, 0);
            const AVDictionaryEntry* mimeEntry = av_dict_get(st->metadata, "mimetype", nullptr, 0);
            const std::string fn = lowerStr(fnEntry ? fnEntry->value : nullptr);
            const std::string mime = lowerStr(mimeEntry ? mimeEntry->value : nullptr);

            const bool isAttachedPic = (st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0 &&
                                       st->attached_pic.data != nullptr &&
                                       st->attached_pic.size > 64;
            const bool isImageAttachment =
                    st->codecpar->codec_type == AVMEDIA_TYPE_ATTACHMENT &&
                    st->codecpar->extradata != nullptr &&
                    st->codecpar->extradata_size > 64 &&
                    (mime.rfind("image/", 0) == 0 ||
                     fn.find(".jpg") != std::string::npos ||
                     fn.find(".jpeg") != std::string::npos ||
                     fn.find(".png") != std::string::npos ||
                     fn.find(".webp") != std::string::npos);

            if (!isAttachedPic && !isImageAttachment) continue;

            const uint8_t* data = isAttachedPic ? st->attached_pic.data : st->codecpar->extradata;
            const size_t size = static_cast<size_t>(isAttachedPic ? st->attached_pic.size : st->codecpar->extradata_size);
            if (size > 16ull * 1024ull * 1024ull) continue;

            int score = isAttachedPic ? 20 : 15;
            const bool namedLand = fn.find("land") != std::string::npos ||
                                   fn.find("backdrop") != std::string::npos ||
                                   fn.find("fanart") != std::string::npos ||
                                   fn.find("banner") != std::string::npos;
            const bool namedPoster = fn.find("poster") != std::string::npos ||
                                     fn.find("cover") != std::string::npos ||
                                     fn.find("folder") != std::string::npos;
            if (preference == EmbeddedArtPreference::Landscape) {
                if (namedLand) score += 30;
                else if (namedPoster) score += 5;
            } else {
                if (namedPoster) score += 30;
                else if (namedLand) score += 5;
            }
            if (fn.find("small_") != std::string::npos) score -= 8;
            candidates.push_back({data, size, score});
        }

        if (candidates.empty()) return out;

        // Decode candidates and score by aspect match + filename hint.
        const int clampedDim = std::clamp(maxDim, 64, 1024);
        int bestTotalScore = -100000;
        LoadedImage bestImg;
        for (const Candidate& c : candidates) {
            if (interrupt.shouldAbort()) return {};
            LoadedImage img = decodeImageMemory(c.data, c.size);
            if (img.pixels == nullptr || img.width < 32 || img.height < 32) continue;
            const float ar = static_cast<float>(img.width) / static_cast<float>(img.height);
            int totalScore = c.score;
            if (preference == EmbeddedArtPreference::Landscape) {
                if (ar >= 1.35f) totalScore += 25;
                else if (ar <= 0.85f) totalScore -= 10;
            } else {
                if (ar <= 0.85f) totalScore += 25;
                else if (ar >= 1.35f) totalScore -= 10;
            }
            if (totalScore > bestTotalScore) {
                bestTotalScore = totalScore;
                bestImg = std::move(img);
            }
        }

        if (bestImg.pixels == nullptr || bestImg.width <= 0 || bestImg.height <= 0) return out;

        const double scale = std::min(1.0,
                static_cast<double>(clampedDim) / static_cast<double>(std::max(bestImg.width, bestImg.height)));
        const int dstW = std::clamp(static_cast<int>(std::lround(bestImg.width * scale)), 1, clampedDim);
        const int dstH = std::clamp(static_cast<int>(std::lround(bestImg.height * scale)), 1, clampedDim);

        if (dstW == bestImg.width && dstH == bestImg.height) {
            const size_t bytes = static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u;
            out.rgba.assign(bestImg.pixels, bestImg.pixels + bytes);
        } else {
            out.rgba = resizeRgbaSrgb(bestImg.pixels, bestImg.width, bestImg.height, dstW, dstH);
        }
        out.width = dstW;
        out.height = dstH;
        out.isThumbnail = true;
        return out;
    } catch (...) {
        return {};
    }
}

float probeVideoDisplayAspect(
        const std::filesystem::path& videoPath,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    try {
        if (videoPath.empty()) return 0.0f;
        if (isCancelled && isCancelled()) return 0.0f;

        ensureAvLogQuiet();
        const std::filesystem::path fullVideo = normalizeLocalPath(videoPath);
        if (!isReadableLocalFile(fullVideo)) return 0.0f;

        FormatGuard fmt;
        fmt.ctx = avformat_alloc_context();
        if (fmt.ctx == nullptr) return 0.0f;

        InterruptState interrupt;
        interrupt.hasDeadline = true;
        interrupt.deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(std::clamp(timeoutMs, 300, 8000));
        interrupt.isCancelled = isCancelled;
        fmt.ctx->interrupt_callback.callback = avInterruptCallback;
        fmt.ctx->interrupt_callback.opaque = &interrupt;

        const std::string url = makeFileProtocolUrl(fullVideo);
        if (avformat_open_input(&fmt.ctx, url.c_str(), nullptr, nullptr) < 0 || fmt.ctx == nullptr) {
            return 0.0f;
        }
        if (interrupt.shouldAbort()) return 0.0f;

        auto findPrimaryVideoStream = [&]() -> AVStream* {
            for (unsigned int i = 0; i < fmt.ctx->nb_streams; i++) {
                AVStream* st = fmt.ctx->streams[i];
                if (st == nullptr || st->codecpar == nullptr) continue;
                if (st->codecpar->codec_type != AVMEDIA_TYPE_VIDEO) continue;
                if ((st->disposition & AV_DISPOSITION_ATTACHED_PIC) != 0) continue;
                return st;
            }
            return nullptr;
        };

        AVStream* st = findPrimaryVideoStream();
        if (st == nullptr || st->codecpar->width <= 0 || st->codecpar->height <= 0) {
            fmt.ctx->probesize = std::min<int64_t>(fmt.ctx->probesize, 256 * 1024);
            fmt.ctx->max_analyze_duration = std::min<int64_t>(fmt.ctx->max_analyze_duration, AV_TIME_BASE / 4);
            avformat_find_stream_info(fmt.ctx, nullptr);
            if (interrupt.shouldAbort()) return 0.0f;
            st = findPrimaryVideoStream();
        }
        if (st == nullptr || st->codecpar == nullptr ||
            st->codecpar->width <= 0 || st->codecpar->height <= 0) {
            return 0.0f;
        }

        double dispW = static_cast<double>(st->codecpar->width);
        double dispH = static_cast<double>(st->codecpar->height);
        const AVRational sar = (st->sample_aspect_ratio.num > 0 && st->sample_aspect_ratio.den > 0)
                ? st->sample_aspect_ratio
                : st->codecpar->sample_aspect_ratio;
        if (sar.num > 0 && sar.den > 0) {
            const double sarVal = static_cast<double>(sar.num) / static_cast<double>(sar.den);
            if (sarVal > 0.25 && sarVal < 4.0) {
                dispW *= sarVal;
            }
        }
        const int cwDeg = getClockwiseRotationDegrees(st, nullptr);
        if (cwDeg == 90 || cwDeg == 270) {
            std::swap(dispW, dispH);
        }
        if (dispH <= 0.0) return 0.0f;
        return static_cast<float>(std::clamp(dispW / dispH, 0.2, 5.0));
    } catch (...) {
        return 0.0f;
    }
}

AudioPcmData extractAudioPcm(
        const std::filesystem::path& audioPath,
        const double maxSeconds,
        const int targetSampleRate,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    AudioPcmData out;
    try {
        if (audioPath.empty() || maxSeconds <= 0.0 || targetSampleRate < 8000) return out;
        if (isCancelled && isCancelled()) return out;

        ensureAvLogQuiet();
        const std::filesystem::path fullAudio = normalizeLocalPath(audioPath);
        if (!isReadableLocalFile(fullAudio)) return out;

        const int sr = std::clamp(targetSampleRate, 8000, 48000);
        const double clampedSec = std::clamp(maxSeconds, 1.0, 20.0);
        const size_t maxFrames = static_cast<size_t>(std::ceil(clampedSec * static_cast<double>(sr)));

        AvDecoderSession session;
        if (!session.open(
                fullAudio,
                AVMEDIA_TYPE_AUDIO,
                std::clamp(timeoutMs, 500, 30000),
                isCancelled,
                /*threadCount=*/1)) {
            return out;
        }

        constexpr int kMaxExtractChannels = 16;
        const int inRate = (session.codec.ctx->sample_rate > 0) ? session.codec.ctx->sample_rate : sr;
        const int inCh = std::max(1, session.codec.ctx->ch_layout.nb_channels);
        const int outCh = std::min(inCh, kMaxExtractChannels);

        ChannelLayoutGuard inLayout;
        if (av_channel_layout_check(&session.codec.ctx->ch_layout) && session.codec.ctx->ch_layout.nb_channels > 0) {
            av_channel_layout_copy(&inLayout.layout, &session.codec.ctx->ch_layout);
        } else {
            av_channel_layout_default(&inLayout.layout, inCh);
        }

        // Resample 1-to-1 preserving every discrete channel without downmixing (handles 5.1, 7.1, 7.1.4, etc.).
        SwrGuard swr;
        const int swrAllocRes = swr_alloc_set_opts2(
                &swr.ctx,
                &inLayout.layout, AV_SAMPLE_FMT_FLT, sr,
                &inLayout.layout, session.codec.ctx->sample_fmt, inRate,
                0, nullptr);
        if (swrAllocRes < 0 || swr.ctx == nullptr || swr_init(swr.ctx) < 0) {
            return out;
        }

        PacketGuard pkt;
        FrameGuard frame;
        if (pkt.pkt == nullptr || frame.frame == nullptr) return out;

        std::vector<float> samples;
        samples.reserve(maxFrames * static_cast<size_t>(outCh));
        std::vector<float> tmpBuf;
        size_t collectedFrames = 0;

        auto appendResampled = [&](const uint8_t** inData, const int inNbSamples) {
            if (collectedFrames >= maxFrames) return;
            const int64_t delay = swr_get_delay(swr.ctx, inRate);
            const int maxOut = static_cast<int>(av_rescale_rnd(
                    delay + inNbSamples, sr, inRate, AV_ROUND_UP));
            if (maxOut <= 0) return;
            const size_t needFloats = static_cast<size_t>(maxOut) * static_cast<size_t>(inCh);
            if (tmpBuf.size() < needFloats) {
                tmpBuf.resize(needFloats);
            }
            uint8_t* outPlanes[1] = { reinterpret_cast<uint8_t*>(tmpBuf.data()) };
            const int got = swr_convert(swr.ctx, outPlanes, maxOut, inData, inNbSamples);
            if (got <= 0) return;
            const size_t take = std::min<size_t>(static_cast<size_t>(got), maxFrames - collectedFrames);
            if (outCh == inCh) {
                samples.insert(samples.end(), tmpBuf.data(), tmpBuf.data() + take * static_cast<size_t>(outCh));
            } else {
                const size_t base = samples.size();
                samples.resize(base + take * static_cast<size_t>(outCh));
                for (size_t f = 0; f < take; f++) {
                    std::memcpy(
                            samples.data() + base + f * static_cast<size_t>(outCh),
                            tmpBuf.data() + f * static_cast<size_t>(inCh),
                            static_cast<size_t>(outCh) * sizeof(float));
                }
            }
            collectedFrames += take;
        };

        while (collectedFrames < maxFrames && !session.shouldAbort()) {
            const int r = av_read_frame(session.fmt.ctx, pkt.pkt);
            if (r < 0) break;
            if (pkt.pkt->stream_index != session.streamIndex) {
                av_packet_unref(pkt.pkt);
                continue;
            }
            const int sendRes = avcodec_send_packet(session.codec.ctx, pkt.pkt);
            av_packet_unref(pkt.pkt);
            if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) continue;

            while (collectedFrames < maxFrames && !session.shouldAbort()) {
                const int recvRes = avcodec_receive_frame(session.codec.ctx, frame.frame);
                if (recvRes != 0) break;
                appendResampled(const_cast<const uint8_t**>(frame.frame->extended_data), frame.frame->nb_samples);
            }
        }

        if (!session.shouldAbort() && collectedFrames < maxFrames) {
            avcodec_send_packet(session.codec.ctx, nullptr);
            while (collectedFrames < maxFrames && avcodec_receive_frame(session.codec.ctx, frame.frame) == 0) {
                appendResampled(const_cast<const uint8_t**>(frame.frame->extended_data), frame.frame->nb_samples);
            }
            appendResampled(nullptr, 0);
        }

        if (session.shouldAbort() || collectedFrames < 64u) {
            return out;
        }

        // Collapse true dual-mono stereo tracks (non-silent and identical L/R) down to mono;
        // never collapse >2 channel surround files.
        int finalCh = outCh;
        if (outCh == 2) {
            bool isMono = true;
            float maxAbs = 0.0f;
            const size_t step = std::max<size_t>(1u, collectedFrames / 2048u);
            for (size_t i = 0; i < collectedFrames; i += step) {
                const float l = samples[i * 2u];
                const float r = samples[i * 2u + 1u];
                maxAbs = std::max(maxAbs, std::max(std::abs(l), std::abs(r)));
                if (std::abs(l - r) > 1e-4f) {
                    isMono = false;
                    break;
                }
            }
            if (isMono && maxAbs > 1e-3f) {
                finalCh = 1;
                std::vector<float> mono(collectedFrames);
                for (size_t i = 0; i < collectedFrames; i++) {
                    mono[i] = samples[i * 2u];
                }
                samples = std::move(mono);
            }
        }

        out.sampleRate = sr;
        out.channels = finalCh;
        out.samples = std::move(samples);
        return out;
    } catch (...) {
        return {};
    }
}

MediaPreviewStream::~MediaPreviewStream() = default;

struct VideoPreviewStream::Impl {
    PreviewMailbox mailbox;
    std::thread worker;

    void stop() {
        mailbox.requestStop();
        if (worker.joinable()) {
            worker.join();
        }
        mailbox.clearFrame();
        mailbox.markStopped();
    }

    ~Impl() {
        stop();
    }
};

VideoPreviewStream::VideoPreviewStream() : impl_(std::make_unique<Impl>()) {}
VideoPreviewStream::~VideoPreviewStream() = default;

bool VideoPreviewStream::start(
        const std::filesystem::path& videoPath, const int frameWidth, const int frameHeight, const int fps) {
    try {
        stop();
        if (videoPath.empty() || frameWidth < 16 || frameHeight < 16) return false;

        ensureAvLogQuiet();
        const std::filesystem::path fullVideo = normalizeLocalPath(videoPath);
        if (!isReadableLocalFile(fullVideo)) return false;

        const int canvasW = std::clamp(frameWidth & ~1, 16, 512);
        const int canvasH = std::clamp(frameHeight & ~1, 16, 512);
        const int targetFps = std::clamp(fps, 5, 30);

        impl_->mailbox.resetForStart();

        Impl* implPtr = impl_.get();

        impl_->worker = std::thread([implPtr, fullVideo, canvasW, canvasH, targetFps]() {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
            auto finish = [&]() {
                implPtr->mailbox.markStopped();
            };

            const unsigned int hwThreads = std::max(1u, std::thread::hardware_concurrency());
            const int decodeThreads = static_cast<int>(std::min<unsigned int>(4u, hwThreads));
            AvDecoderSession session;
            if (!session.open(
                    fullVideo,
                    AVMEDIA_TYPE_VIDEO,
                    /*timeoutMs=*/0,
                    /*isCancelled=*/{},
                    decodeThreads,
                    &implPtr->mailbox.stopRequested)) {
                finish();
                return;
            }

            PacketGuard pkt;
            FrameGuard frame;
            if (pkt.pkt == nullptr || frame.frame == nullptr) {
                finish();
                return;
            }

            SwsGuard sws;
            int cSw = 0, cSh = 0, cDw = 0, cDh = 0;
            AVPixelFormat cFmt = AV_PIX_FMT_NONE;

            const size_t canvasBytes = static_cast<size_t>(canvasW) * static_cast<size_t>(canvasH) * 4u;
            std::vector<uint8_t> scaledBuf;
            std::vector<uint8_t> rotBuf;
            std::vector<uint8_t> canvasBuf(canvasBytes);

            const double tb = (session.stream->time_base.den > 0) ? av_q2d(session.stream->time_base) : (1.0 / 1000.0);
            double defaultFrameStep = 1.0 / static_cast<double>(targetFps);
            const AVRational avgRate = av_guess_frame_rate(session.fmt.ctx, session.stream, nullptr);
            if (avgRate.num > 0 && avgRate.den > 0) {
                const double r = av_q2d(avgRate);
                if (r >= 1.0 && r <= 240.0) {
                    defaultFrameStep = 1.0 / r;
                }
            }
            const double targetStepSec = 1.0 / static_cast<double>(targetFps);

            bool firstPtsValid = false;
            double firstPtsSec = 0.0;
            double lastPtsSec = 0.0;
            double nextEmitRelSec = 0.0;
            std::chrono::steady_clock::time_point loopWallStart{};
            uint64_t framesInLoop = 0;

            auto publishFrame = [&](const AVFrame* f) -> bool {
                double ptsSec = 0.0;
                const int64_t rawTs = (f->best_effort_timestamp != AV_NOPTS_VALUE) ? f->best_effort_timestamp : f->pts;
                if (rawTs != AV_NOPTS_VALUE) {
                    ptsSec = static_cast<double>(rawTs) * tb;
                } else {
                    ptsSec = firstPtsValid ? (lastPtsSec + defaultFrameStep) : 0.0;
                }

                if (!firstPtsValid) {
                    firstPtsValid = true;
                    firstPtsSec = ptsSec;
                    lastPtsSec = ptsSec;
                    nextEmitRelSec = 0.0;
                    loopWallStart = std::chrono::steady_clock::now();
                } else {
                    if (ptsSec < lastPtsSec - 0.5) {
                        // Timestamp discontinuity / wrap.
                        firstPtsSec = ptsSec;
                        nextEmitRelSec = 0.0;
                        loopWallStart = std::chrono::steady_clock::now();
                    }
                    lastPtsSec = ptsSec;
                }

                const double relSec = std::max(0.0, ptsSec - firstPtsSec);
                // Drop intermediate frames when source FPS exceeds preview FPS (saves sws_scale work).
                if (framesInLoop > 0 && relSec + targetStepSec * 0.35 < nextEmitRelSec) {
                    return true;
                }

                const int cwDeg = getClockwiseRotationDegrees(session.stream, f);
                const bool swapDims = (cwDeg == 90 || cwDeg == 270);
                const AVRational sar = (f->sample_aspect_ratio.num > 0 && f->sample_aspect_ratio.den > 0)
                        ? f->sample_aspect_ratio
                        : session.stream->sample_aspect_ratio;
                int fitW = 0, fitH = 0;
                computeFitDims(
                        f->width, f->height, sar,
                        swapDims ? canvasH : canvasW,
                        swapDims ? canvasW : canvasH,
                        /*allowUpscale=*/true,
                        fitW, fitH);

                if (!scaleFrameToRgba(f, fitW, fitH, sws, cSw, cSh, cFmt, cDw, cDh, scaledBuf)) {
                    return true;
                }

                const uint8_t* finalSrc = scaledBuf.data();
                int finalW = fitW;
                int finalH = fitH;
                if (cwDeg != 0) {
                    rotateRgbaClockwise(scaledBuf.data(), fitW, fitH, cwDeg, rotBuf, finalW, finalH);
                    finalSrc = rotBuf.data();
                }

                // Letterbox onto opaque black canvas (canvasW x canvasH) matching tile preview expectations.
                if (finalW == canvasW && finalH == canvasH) {
                    std::memcpy(canvasBuf.data(), finalSrc, canvasBytes);
                } else {
                    for (size_t i = 0; i < canvasBytes; i += 4u) {
                        canvasBuf[i + 0] = 0;
                        canvasBuf[i + 1] = 0;
                        canvasBuf[i + 2] = 0;
                        canvasBuf[i + 3] = 255;
                    }
                    const int ox = std::max(0, (canvasW - finalW) / 2);
                    const int oy = std::max(0, (canvasH - finalH) / 2);
                    const int copyW = std::min(finalW, canvasW - ox);
                    const int copyH = std::min(finalH, canvasH - oy);
                    for (int y = 0; y < copyH; y++) {
                        std::memcpy(
                                canvasBuf.data() + (static_cast<size_t>(oy + y) * static_cast<size_t>(canvasW) + static_cast<size_t>(ox)) * 4u,
                                finalSrc + static_cast<size_t>(y) * static_cast<size_t>(finalW) * 4u,
                                static_cast<size_t>(copyW) * 4u);
                    }
                }

                // Pace playback to real-time PTS.
                if (framesInLoop > 0) {
                    const auto targetTime = loopWallStart +
                            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                    std::chrono::duration<double>(relSec));
                    const auto now = std::chrono::steady_clock::now();
                    if (now < targetTime) {
                        if (!implPtr->mailbox.waitPacedUntil(targetTime)) return false;
                    } else if (now > targetTime + std::chrono::milliseconds(300)) {
                        loopWallStart = now - std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                std::chrono::duration<double>(relSec));
                    }
                }

                implPtr->mailbox.publishFrame(canvasBuf.data(), canvasBytes, canvasW, canvasH);

                framesInLoop++;
                nextEmitRelSec = relSec + targetStepSec;
                return true;
            };

            while (!implPtr->mailbox.isStopRequested()) {
                const int r = av_read_frame(session.fmt.ctx, pkt.pkt);
                if (r == AVERROR_EOF) {
                    // Drain any buffered frames before looping back to start.
                    avcodec_send_packet(session.codec.ctx, nullptr);
                    while (!implPtr->mailbox.isStopRequested() &&
                           avcodec_receive_frame(session.codec.ctx, frame.frame) == 0) {
                        if (!publishFrame(frame.frame)) break;
                    }
                    if (implPtr->mailbox.isStopRequested() || framesInLoop == 0) {
                        break;
                    }
                    // Loop seamlessly back to start.
                    const int64_t startTs = (session.fmt.ctx->start_time != AV_NOPTS_VALUE) ? session.fmt.ctx->start_time : 0;
                    if (av_seek_frame(session.fmt.ctx, -1, startTs, AVSEEK_FLAG_BACKWARD) < 0) {
                        break;
                    }
                    avcodec_flush_buffers(session.codec.ctx);
                    firstPtsValid = false;
                    framesInLoop = 0;
                    continue;
                }
                if (r < 0) {
                    break;
                }
                if (pkt.pkt->stream_index != session.streamIndex) {
                    av_packet_unref(pkt.pkt);
                    continue;
                }
                const int sendRes = avcodec_send_packet(session.codec.ctx, pkt.pkt);
                av_packet_unref(pkt.pkt);
                if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) continue;

                while (!implPtr->mailbox.isStopRequested()) {
                    const int recvRes = avcodec_receive_frame(session.codec.ctx, frame.frame);
                    if (recvRes != 0) break;
                    if (!publishFrame(frame.frame)) break;
                }
            }

            finish();
        });
        return true;
    } catch (...) {
        stop();
        return false;
    }
}

void VideoPreviewStream::stop() {
    if (impl_) {
        impl_->stop();
    }
}

bool VideoPreviewStream::isRunning() const {
    return impl_ && impl_->mailbox.isRunning();
}

bool VideoPreviewStream::takeLatestFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH) {
    return impl_ && impl_->mailbox.takeLatestFrame(outRgba, outW, outH);
}

// ============================================================================
// AudioPreviewStream: in-process libav* + waveOut playback synced with live
// flowing glowing FFT sine waves (transparent RGBA, non-linear tapered ends).
// ============================================================================

struct AudioPreviewStream::Impl {
    static constexpr int kPlaybackRate = 44100;
    static constexpr size_t kRingFrames = 44100u * 4u;  // 4 seconds per discrete channel
    static constexpr int kMaxVisChannels = audio_vis::kMaxChannels;

    PreviewMailbox mailbox;
    std::atomic<int> displayChannels{0};  // 1..16 discrete channels (0 until stream opened)
    std::atomic<float> volume01{0.20f};   // 0..1 UI volume (mapped perceptually for speaker output)

    std::mutex ringMutex;
    std::vector<std::vector<float>> ringCh;  // [channel][ringFrame]
    int64_t ringWriteSample = 0;  // total monotonic frames pushed so far

    std::mutex playbackClockMutex;
    bool playbackStarted = false;
    std::chrono::steady_clock::time_point playbackStartWall{};

#ifdef _WIN32
    std::mutex waveOutMutex;
    HWAVEOUT hWaveOut = nullptr;
    UniqueWinHandle waveEvent;
#endif

    std::thread audioThread;
    std::thread renderThread;

    void stop() {
        mailbox.requestStop();
#ifdef _WIN32
        {
            const std::lock_guard<std::mutex> lock(waveOutMutex);
            if (hWaveOut != nullptr) {
                waveOutReset(hWaveOut);
            }
            if (waveEvent) {
                SetEvent(waveEvent.get());
            }
        }
#endif
        if (audioThread.joinable()) {
            audioThread.join();
        }
        if (renderThread.joinable()) {
            renderThread.join();
        }
#ifdef _WIN32
        {
            const std::lock_guard<std::mutex> lock(waveOutMutex);
            waveEvent.reset();
        }
#endif
        {
            const std::lock_guard<std::mutex> lock(ringMutex);
            ringCh.clear();
            ringWriteSample = 0;
        }
        {
            const std::lock_guard<std::mutex> lock(playbackClockMutex);
            playbackStarted = false;
            playbackStartWall = {};
        }
        mailbox.clearFrame();
        mailbox.markStopped();
    }

    int64_t queryAudibleSample(const bool usingWaveOut) {
#ifdef _WIN32
        if (usingWaveOut) {
            const std::lock_guard<std::mutex> lock(waveOutMutex);
            if (hWaveOut != nullptr) {
                MMTIME mmt{};
                mmt.wType = TIME_SAMPLES;
                if (waveOutGetPosition(hWaveOut, &mmt, sizeof(mmt)) == MMSYSERR_NOERROR) {
                    if (mmt.wType == TIME_SAMPLES) {
                        return static_cast<int64_t>(mmt.u.sample);
                    }
                    if (mmt.wType == TIME_BYTES) {
                        return static_cast<int64_t>(mmt.u.cb / 4u);
                    }
                }
            }
        }
#else
        (void)usingWaveOut;
#endif
        std::chrono::steady_clock::time_point startWall{};
        {
            const std::lock_guard<std::mutex> lock(playbackClockMutex);
            if (!playbackStarted) {
                return 0;
            }
            startWall = playbackStartWall;
        }
        const double elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - startWall).count();
        return static_cast<int64_t>(std::max(0.0, elapsedSec * static_cast<double>(kPlaybackRate)));
    }

    ~Impl() {
        stop();
    }
};

AudioPreviewStream::AudioPreviewStream() : impl_(std::make_unique<Impl>()) {}
AudioPreviewStream::~AudioPreviewStream() = default;

bool AudioPreviewStream::start(
        const std::filesystem::path& audioPath,
        const int frameDim,
        const int fps,
        const float initialVolume01) {
    try {
        stop();
        if (audioPath.empty()) return false;

        impl_->volume01.store(std::clamp(initialVolume01, 0.0f, 1.0f), std::memory_order_release);

        ensureAvLogQuiet();
        const std::filesystem::path fullAudio = normalizeLocalPath(audioPath);
        if (!isReadableLocalFile(fullAudio)) return false;

        const int dim = std::clamp(frameDim & ~1, 128, 512);
        const int targetFps = std::clamp(fps, 15, 60);

        {
            const std::lock_guard<std::mutex> lock(impl_->ringMutex);
            impl_->ringCh.clear();
            impl_->ringWriteSample = 0;
        }
        {
            const std::lock_guard<std::mutex> lock(impl_->playbackClockMutex);
            impl_->playbackStarted = false;
            impl_->playbackStartWall = {};
        }

        impl_->mailbox.resetForStart();
        impl_->displayChannels.store(0, std::memory_order_release);

        Impl* implPtr = impl_.get();
        auto waveOutReady = std::make_shared<std::atomic<bool>>(false);

        // Thread 1: Decode audio in-process via libav*, preserving ALL discrete channels (up to 16)
        // in the visualizer ring buffer while playing stereo downmix (with LFE mixed in) via waveOut.
        impl_->audioThread = std::thread([implPtr, fullAudio, waveOutReady]() {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
            auto finishAudio = [&]() {
                implPtr->mailbox.requestStop();
            };

            AvDecoderSession session;
            if (!session.open(
                    fullAudio,
                    AVMEDIA_TYPE_AUDIO,
                    /*timeoutMs=*/0,
                    /*isCancelled=*/{},
                    /*threadCount=*/1,
                    &implPtr->mailbox.stopRequested)) {
                finishAudio();
                return;
            }

            const int inRate = (session.codec.ctx->sample_rate > 0) ? session.codec.ctx->sample_rate : Impl::kPlaybackRate;
            const int inCh = std::max(1, session.codec.ctx->ch_layout.nb_channels);
            const int visCh = std::min(inCh, Impl::kMaxVisChannels);

            {
                const std::lock_guard<std::mutex> lock(implPtr->ringMutex);
                implPtr->ringCh.assign(static_cast<size_t>(visCh), std::vector<float>(Impl::kRingFrames, 0.0f));
                implPtr->ringWriteSample = 0;
            }
            implPtr->displayChannels.store(visCh, std::memory_order_release);

            ChannelLayoutGuard inLayout;
            if (av_channel_layout_check(&session.codec.ctx->ch_layout) && session.codec.ctx->ch_layout.nb_channels > 0) {
                av_channel_layout_copy(&inLayout.layout, &session.codec.ctx->ch_layout);
            } else {
                av_channel_layout_default(&inLayout.layout, inCh);
            }

            // Stage 1 resampler: inRate -> 44100 Hz float32 preserving ALL discrete channels 1-to-1.
            SwrGuard swrVis;
            const int swrVisRes = swr_alloc_set_opts2(
                    &swrVis.ctx,
                    &inLayout.layout, AV_SAMPLE_FMT_FLT, Impl::kPlaybackRate,
                    &inLayout.layout, session.codec.ctx->sample_fmt, inRate,
                    0, nullptr);
            if (swrVisRes < 0 || swrVis.ctx == nullptr || swr_init(swrVis.ctx) < 0) {
                finishAudio();
                return;
            }

            // Stage 2 (for >2ch): same-rate 44100 -> 44100 stereo downmix WITH LFE mixed in (lfe_mix_level=0.65).
            // Falls back gracefully to even/odd channel folding for exotic/unmapped layouts (e.g., 12ch/16ch).
            SwrGuard swrDownmix;
            bool useSwrDownmix = false;
            if (inCh > 2) {
                ChannelLayoutGuard stereoLayout;
                av_channel_layout_default(&stereoLayout.layout, 2);
                if (swr_alloc_set_opts2(
                        &swrDownmix.ctx,
                        &stereoLayout.layout, AV_SAMPLE_FMT_S16, Impl::kPlaybackRate,
                        &inLayout.layout, AV_SAMPLE_FMT_FLT, Impl::kPlaybackRate,
                        0, nullptr) >= 0 && swrDownmix.ctx != nullptr) {
                    av_opt_set_double(swrDownmix.ctx, "lfe_mix_level", 0.65, 0);
                    if (swr_init(swrDownmix.ctx) >= 0) {
                        useSwrDownmix = true;
                    } else {
                        swr_free(&swrDownmix.ctx);
                    }
                }
            }

            PacketGuard pkt;
            FrameGuard frame;
            if (pkt.pkt == nullptr || frame.frame == nullptr) {
                finishAudio();
                return;
            }

            constexpr size_t kChunkFrames = 1102u;  // ~25 ms @ 44100 Hz for responsive volume adjustment
            constexpr size_t kNumBufs = 4u;         // ~100 ms total waveOut queue headroom
            std::vector<std::vector<int16_t>> pcmBufs(kNumBufs, std::vector<int16_t>(kChunkFrames * 2u, 0));
            size_t nextBufIdx = 0;
            bool waveOpenOk = false;

#ifdef _WIN32
            WAVEHDR hdrs[kNumBufs]{};
            UniqueWinHandle localEvent(CreateEventW(nullptr, FALSE, FALSE, nullptr));
            HANDLE waitEvent = nullptr;
            HWAVEOUT localOut = nullptr;
            if (localEvent) {
                WAVEFORMATEX wfx{};
                wfx.wFormatTag = WAVE_FORMAT_PCM;
                wfx.nChannels = 2;
                wfx.nSamplesPerSec = Impl::kPlaybackRate;
                wfx.wBitsPerSample = 16;
                wfx.nBlockAlign = 4;
                wfx.nAvgBytesPerSec = Impl::kPlaybackRate * 4;
                if (waveOutOpen(&localOut, WAVE_MAPPER, &wfx,
                        reinterpret_cast<DWORD_PTR>(localEvent.get()), 0, CALLBACK_EVENT) == MMSYSERR_NOERROR) {
                    bool shouldCloseImmediately = false;
                    {
                        const std::lock_guard<std::mutex> lock(implPtr->waveOutMutex);
                        if (implPtr->mailbox.isStopRequested()) {
                            shouldCloseImmediately = true;
                        } else {
                            implPtr->hWaveOut = localOut;
                            implPtr->waveEvent = std::move(localEvent);
                            waitEvent = implPtr->waveEvent.get();
                            waveOpenOk = true;
                            for (size_t i = 0; i < kNumBufs; i++) {
                                hdrs[i].lpData = reinterpret_cast<LPSTR>(pcmBufs[i].data());
                                hdrs[i].dwBufferLength = static_cast<DWORD>(kChunkFrames * 2u * sizeof(int16_t));
                                waveOutPrepareHeader(localOut, &hdrs[i], sizeof(WAVEHDR));
                                hdrs[i].dwFlags |= WHDR_DONE;
                            }
                            waveOutReady->store(true, std::memory_order_release);
                        }
                    }
                    if (shouldCloseImmediately) {
                        waveOutClose(localOut);
                        localOut = nullptr;
                        localEvent.reset();
                    }
                } else {
                    localEvent.reset();
                }
            }
#endif

            std::vector<float> pendingMulti;
            pendingMulti.reserve(kChunkFrames * static_cast<size_t>(inCh) * 4u);
            std::vector<float> resampScratch;
            std::vector<int16_t> stereoScratch(kChunkFrames * 2u);
            int64_t totalSentFrames = 0;
            constexpr int64_t kFadeInFrames = 2205;  // 50 ms smooth click-free fade-in
            auto volumeToSpeakerGain = [](const float v01) -> float {
                const float clamped = std::clamp(v01, 0.0f, 1.0f);
                if (clamped <= 0.0001f) return 0.0f;
                return std::pow(clamped, 1.6f);  // perceptual loudness curve (20% -> ~-22 dB)
            };
            float smoothedSpeakerGain = volumeToSpeakerGain(implPtr->volume01.load(std::memory_order_acquire));
            constexpr float kVolSmoothAlpha = 1.0f / 660.0f;  // ~15 ms ramp @ 44.1 kHz (click-free)
            const auto wallFallbackStart = std::chrono::steady_clock::now();
            {
                const std::lock_guard<std::mutex> lock(implPtr->playbackClockMutex);
                implPtr->playbackStartWall = wallFallbackStart;
                implPtr->playbackStarted = true;
            }

            auto floatToS16 = [](const float x) -> int16_t {
                const float c = std::clamp(x, -1.0f, 1.0f);
                return static_cast<int16_t>(std::lround(c * 32767.0f));
            };

            auto submitMultiChunk = [&](const float* multiF32, const size_t frames) -> bool {
                if (frames == 0 || implPtr->mailbox.isStopRequested()) return false;

                // Wait for the next waveOut buffer slot to be free (or pace in silent fallback mode).
#ifdef _WIN32
                if (waveOpenOk) {
                    while (!implPtr->mailbox.isStopRequested() &&
                           (hdrs[nextBufIdx].dwFlags & WHDR_DONE) == 0) {
                        WaitForSingleObject(waitEvent, 15);
                    }
                    if (implPtr->mailbox.isStopRequested()) return false;
                } else
#endif
                {
                    const auto target = wallFallbackStart +
                            std::chrono::microseconds((totalSentFrames * 1000000LL) / Impl::kPlaybackRate);
                    if (!implPtr->mailbox.waitPacedUntil(target)) return false;
                }

                // Produce stereo S16 for waveOut playback from the discrete multi-channel float chunk.
                if (stereoScratch.size() < frames * 2u) {
                    stereoScratch.resize(frames * 2u);
                }
                if (inCh == 1) {
                    for (size_t i = 0; i < frames; i++) {
                        const int16_t s = floatToS16(multiF32[i]);
                        stereoScratch[i * 2u + 0] = s;
                        stereoScratch[i * 2u + 1] = s;
                    }
                } else if (inCh == 2) {
                    for (size_t i = 0; i < frames; i++) {
                        stereoScratch[i * 2u + 0] = floatToS16(multiF32[i * 2u + 0]);
                        stereoScratch[i * 2u + 1] = floatToS16(multiF32[i * 2u + 1]);
                    }
                } else if (useSwrDownmix) {
                    const uint8_t* inPlanes[1] = { reinterpret_cast<const uint8_t*>(multiF32) };
                    uint8_t* outPlanes[1] = { reinterpret_cast<uint8_t*>(stereoScratch.data()) };
                    const int got = swr_convert(swrDownmix.ctx, outPlanes, static_cast<int>(frames),
                            inPlanes, static_cast<int>(frames));
                    if (got < static_cast<int>(frames)) {
                        std::fill(stereoScratch.begin() + std::max(0, got) * 2,
                                stereoScratch.begin() + static_cast<ptrdiff_t>(frames * 2u), int16_t{0});
                    }
                } else {
                    // Fallback stereo fold-down for exotic/unmapped layouts (e.g., 12ch/16ch ambisonic/object).
                    const float norm = 1.0f / std::sqrt(static_cast<float>(inCh) * 0.5f);
                    for (size_t i = 0; i < frames; i++) {
                        float sumL = 0.0f, sumR = 0.0f;
                        const float* fp = multiF32 + i * static_cast<size_t>(inCh);
                        for (int c = 0; c < inCh; c++) {
                            if ((c & 1) == 0) sumL += fp[c];
                            else sumR += fp[c];
                        }
                        stereoScratch[i * 2u + 0] = floatToS16(std::tanh(sumL * norm));
                        stereoScratch[i * 2u + 1] = floatToS16(std::tanh(sumR * norm));
                    }
                }

                auto& dstBuf = pcmBufs[nextBufIdx];
                if (dstBuf.size() < frames * 2u) {
                    dstBuf.resize(frames * 2u);
                }

                // Apply click-free 50 ms fade-in + perceptual speaker volume (without attenuating the visualizer).
                const float targetSpeakerGain = volumeToSpeakerGain(implPtr->volume01.load(std::memory_order_acquire));
                {
                    const std::lock_guard<std::mutex> lock(implPtr->ringMutex);
                    int64_t wPos = implPtr->ringWriteSample;
                    for (size_t i = 0; i < frames; i++) {
                        float fadeGain = 1.0f;
                        const int64_t sampleIdx = totalSentFrames + static_cast<int64_t>(i);
                        if (sampleIdx < kFadeInFrames) {
                            const float t = static_cast<float>(sampleIdx) / static_cast<float>(kFadeInFrames);
                            fadeGain = 0.5f - 0.5f * std::cos(audio_vis::kPi * t);
                        }
                        smoothedSpeakerGain += (targetSpeakerGain - smoothedSpeakerGain) * kVolSmoothAlpha;
                        const float outGain = fadeGain * smoothedSpeakerGain;
                        dstBuf[i * 2u + 0] = static_cast<int16_t>(std::lround(static_cast<float>(stereoScratch[i * 2u + 0]) * outGain));
                        dstBuf[i * 2u + 1] = static_cast<int16_t>(std::lround(static_cast<float>(stereoScratch[i * 2u + 1]) * outGain));

                        const size_t ri = static_cast<size_t>(wPos % static_cast<int64_t>(Impl::kRingFrames));
                        const float* fp = multiF32 + i * static_cast<size_t>(inCh);
                        for (int c = 0; c < visCh; c++) {
                            implPtr->ringCh[static_cast<size_t>(c)][ri] = fp[c] * fadeGain;
                        }
                        wPos++;
                    }
                    implPtr->ringWriteSample = wPos;
                }
                totalSentFrames += static_cast<int64_t>(frames);

#ifdef _WIN32
                if (waveOpenOk) {
                    const std::lock_guard<std::mutex> lock(implPtr->waveOutMutex);
                    if (implPtr->hWaveOut == nullptr || implPtr->mailbox.isStopRequested()) {
                        return false;
                    }
                    hdrs[nextBufIdx].dwBufferLength = static_cast<DWORD>(frames * 2u * sizeof(int16_t));
                    hdrs[nextBufIdx].dwFlags &= ~WHDR_DONE;
                    waveOutWrite(implPtr->hWaveOut, &hdrs[nextBufIdx], sizeof(WAVEHDR));
                }
#endif
                nextBufIdx = (nextBufIdx + 1u) % kNumBufs;
                return true;
            };

            auto pushResampled = [&](const uint8_t** inData, const int inNbSamples) -> bool {
                const int64_t delay = swr_get_delay(swrVis.ctx, inRate);
                const int maxOut = static_cast<int>(av_rescale_rnd(
                        delay + inNbSamples, Impl::kPlaybackRate, inRate, AV_ROUND_UP));
                if (maxOut <= 0) return true;
                const size_t needFloats = static_cast<size_t>(maxOut) * static_cast<size_t>(inCh);
                if (resampScratch.size() < needFloats) {
                    resampScratch.resize(needFloats);
                }
                uint8_t* outPlanes[1] = { reinterpret_cast<uint8_t*>(resampScratch.data()) };
                const int got = swr_convert(swrVis.ctx, outPlanes, maxOut, inData, inNbSamples);
                if (got <= 0) return true;
                pendingMulti.insert(
                        pendingMulti.end(),
                        resampScratch.data(),
                        resampScratch.data() + static_cast<size_t>(got) * static_cast<size_t>(inCh));
                const size_t chunkFloats = kChunkFrames * static_cast<size_t>(inCh);
                size_t consumed = 0;
                while (pendingMulti.size() - consumed >= chunkFloats) {
                    if (!submitMultiChunk(pendingMulti.data() + consumed, kChunkFrames)) return false;
                    consumed += chunkFloats;
                }
                if (consumed > 0) {
                    pendingMulti.erase(pendingMulti.begin(), pendingMulti.begin() + static_cast<ptrdiff_t>(consumed));
                }
                return true;
            };

            uint64_t decodedPacketsThisLoop = 0;
            while (!implPtr->mailbox.isStopRequested()) {
                const int r = av_read_frame(session.fmt.ctx, pkt.pkt);
                if (r == AVERROR_EOF) {
                    avcodec_send_packet(session.codec.ctx, nullptr);
                    while (!implPtr->mailbox.isStopRequested() &&
                           avcodec_receive_frame(session.codec.ctx, frame.frame) == 0) {
                        if (!pushResampled(const_cast<const uint8_t**>(frame.frame->extended_data), frame.frame->nb_samples)) {
                            break;
                        }
                    }
                    pushResampled(nullptr, 0);
                    if (implPtr->mailbox.isStopRequested() || decodedPacketsThisLoop == 0) {
                        break;
                    }
                    const int64_t startTs = (session.fmt.ctx->start_time != AV_NOPTS_VALUE) ? session.fmt.ctx->start_time : 0;
                    if (av_seek_frame(session.fmt.ctx, -1, startTs, AVSEEK_FLAG_BACKWARD) < 0) {
                        break;
                    }
                    avcodec_flush_buffers(session.codec.ctx);
                    decodedPacketsThisLoop = 0;
                    continue;
                }
                if (r < 0) break;
                if (pkt.pkt->stream_index != session.streamIndex) {
                    av_packet_unref(pkt.pkt);
                    continue;
                }
                decodedPacketsThisLoop++;
                const int sendRes = avcodec_send_packet(session.codec.ctx, pkt.pkt);
                av_packet_unref(pkt.pkt);
                if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) continue;

                while (!implPtr->mailbox.isStopRequested()) {
                    const int recvRes = avcodec_receive_frame(session.codec.ctx, frame.frame);
                    if (recvRes != 0) break;
                    if (!pushResampled(const_cast<const uint8_t**>(frame.frame->extended_data), frame.frame->nb_samples)) {
                        break;
                    }
                }
            }

#ifdef _WIN32
            if (waveOpenOk) {
                HWAVEOUT toClose = nullptr;
                {
                    const std::lock_guard<std::mutex> lock(implPtr->waveOutMutex);
                    toClose = implPtr->hWaveOut;
                    implPtr->hWaveOut = nullptr;
                    if (toClose != nullptr) {
                        waveOutReset(toClose);
                        for (size_t i = 0; i < kNumBufs; i++) {
                            waveOutUnprepareHeader(toClose, &hdrs[i], sizeof(WAVEHDR));
                        }
                    }
                }
                if (toClose != nullptr) {
                    waveOutClose(toClose);
                }
            }
#endif
            finishAudio();
        });

        // Thread 2: Real-time 30fps flowing FFT sine-wave visualizer synced to exact audible sample position.
        // Supports ANY channel layout (mono, stereo, 5.1, 7.1, 7.1.4 Atmos, up to 16 discrete channels).
        impl_->renderThread = std::thread([implPtr, dim, targetFps, waveOutReady]() {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
            constexpr size_t kFftSize = audio_vis::kFftSize;
            constexpr size_t kHistSlices = audio_vis::kEnvSlices;

            struct BandAnimState {
                float smoothAmp = 0.06f;
                float smoothFreqHz = 220.0f;
                float phase = 0.0f;
                std::array<float, kHistSlices> history{};
            };

            // Up to 16 channels x up to 6 bands (only active channels/bands are evaluated each frame).
            std::array<std::array<BandAnimState, audio_vis::kMaxBands>, Impl::kMaxVisChannels> states{};
            for (int c = 0; c < Impl::kMaxVisChannels; c++) {
                for (size_t b = 0; b < audio_vis::kMaxBands; b++) {
                    auto& st = states[static_cast<size_t>(c)][b];
                    st.phase = static_cast<float>(c) * 1.13f + static_cast<float>(b) * 0.87f;
                    st.history.fill(0.06f);
                }
            }

            // Preallocate all DSP, curve, blur, and RGBA buffers once so frames do zero heap allocations.
            audio_vis::AudioWaveformRenderer renderer(dim);
            std::vector<std::vector<float>> chWins;
            std::vector<uint8_t> rgba(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 0);

            const auto frameInterval = std::chrono::microseconds(1000000LL / targetFps);
            const float dt = 1.0f / static_cast<float>(targetFps);
            auto nextTick = std::chrono::steady_clock::now();
            float agcPeak = 0.85f;
            int64_t lastSamplePos = -1;

            while (!implPtr->mailbox.isStopRequested()) {
                const int channels = implPtr->displayChannels.load(std::memory_order_acquire);
                int64_t written = 0;
                {
                    const std::lock_guard<std::mutex> lock(implPtr->ringMutex);
                    written = implPtr->ringWriteSample;
                }
                if (channels <= 0 || written < static_cast<int64_t>(kFftSize)) {
                    implPtr->mailbox.waitPacedFor(std::chrono::milliseconds(12));
                    nextTick = std::chrono::steady_clock::now();
                    continue;
                }

                if (static_cast<int>(chWins.size()) != channels) {
                    chWins.assign(static_cast<size_t>(channels), std::vector<float>(kFftSize, 0.0f));
                }

                // Read the exact 2048-sample audio window centered at the audible playback cursor for ALL channels.
                const bool useWo = waveOutReady->load(std::memory_order_acquire);
                int64_t playPos = implPtr->queryAudibleSample(useWo);
                if (playPos < lastSamplePos && useWo) {
                    playPos = lastSamplePos;
                }
                lastSamplePos = playPos;

                {
                    const std::lock_guard<std::mutex> lock(implPtr->ringMutex);
                    if (static_cast<int>(implPtr->ringCh.size()) < channels) continue;
                    const int64_t newest = implPtr->ringWriteSample;
                    const int64_t oldest = std::max<int64_t>(0, newest - static_cast<int64_t>(Impl::kRingFrames));
                    const int64_t minCenter = oldest + static_cast<int64_t>(kFftSize / 2);
                    const int64_t maxCenter = newest - static_cast<int64_t>(kFftSize / 2);
                    const int64_t center = (maxCenter >= minCenter)
                            ? std::clamp(playPos, minCenter, maxCenter)
                            : maxCenter;
                    const int64_t startIdx = std::max<int64_t>(oldest, center - static_cast<int64_t>(kFftSize / 2));
                    for (int ch = 0; ch < channels; ch++) {
                        const auto& srcRing = implPtr->ringCh[static_cast<size_t>(ch)];
                        auto& dstWin = chWins[static_cast<size_t>(ch)];
                        for (size_t i = 0; i < kFftSize; i++) {
                            const size_t ri = static_cast<size_t>((startIdx + static_cast<int64_t>(i)) %
                                    static_cast<int64_t>(Impl::kRingFrames));
                            dstWin[i] = srcRing[ri];
                        }
                    }
                }

                const auto bands = audio_vis::frequencyBandsForChannels(channels, /*liveProfile=*/true);
                const size_t numBands = bands.size();

                float frameMaxEnergy = 0.0f;
                float instEnergy[Impl::kMaxVisChannels][audio_vis::kMaxBands]{};
                float instFreq[Impl::kMaxVisChannels][audio_vis::kMaxBands]{};

                for (int ch = 0; ch < channels; ch++) {
                    renderer.analyzeChannelBands(
                            chWins[static_cast<size_t>(ch)].data(),
                            kFftSize,
                            static_cast<float>(Impl::kPlaybackRate),
                            bands,
                            instEnergy[ch],
                            instFreq[ch]);
                    for (size_t b = 0; b < numBands; b++) {
                        if (instEnergy[ch][b] > frameMaxEnergy) {
                            frameMaxEnergy = instEnergy[ch][b];
                        }
                    }
                }

                // Smooth automatic gain control so quiet & loud tracks both stay vivid without clipping.
                if (frameMaxEnergy > agcPeak) {
                    agcPeak = agcPeak * 0.72f + frameMaxEnergy * 0.28f;
                } else {
                    agcPeak = std::max(0.45f, agcPeak * 0.985f + frameMaxEnergy * 0.015f);
                }

                renderer.beginFrame(dim);

                const size_t totalWaves = static_cast<size_t>(channels) * numBands;
                const float densityScale = std::clamp(8.0f / static_cast<float>(std::max<size_t>(8u, totalWaves)), 0.52f, 1.0f);
                const float idleFloor = (channels > 2) ? 0.03f : 0.08f;

                for (int ch = 0; ch < channels; ch++) {
                    for (size_t b = 0; b < numBands; b++) {
                        BandAnimState& st = states[static_cast<size_t>(ch)][b];
                        const float norm = std::clamp(instEnergy[ch][b] / std::max(0.25f, agcPeak), 0.0f, 1.0f);
                        const float targetAmp = idleFloor + (1.0f - idleFloor) * std::sqrt(norm);
                        const float alpha = (targetAmp > st.smoothAmp) ? 0.44f : 0.16f;
                        st.smoothAmp += (targetAmp - st.smoothAmp) * alpha;

                        if (norm > 0.05f) {
                            st.smoothFreqHz += (instFreq[ch][b] - st.smoothFreqHz) * 0.16f;
                        }

                        // Scroll energy envelope right-to-left across the tile so beats flow through
                        // the tapered ends in sync with the audio.
                        for (size_t s = 0; s + 1 < kHistSlices; s++) {
                            st.history[s] = st.history[s + 1];
                        }
                        st.history[kHistSlices - 1] = st.smoothAmp;

                        const float freqLog = audio_vis::normalizedFreqLog(st.smoothFreqHz);
                        const float phaseSpeed = (2.6f + 6.4f * freqLog) * (0.55f + 0.85f * st.smoothAmp);
                        st.phase += dt * phaseSpeed;
                        if (st.phase > audio_vis::kTwoPi * 64.0f) {
                            st.phase -= audio_vis::kTwoPi * 64.0f;
                        }

                        audio_vis::AudioWaveformRenderer::WaveDesc desc;
                        desc.channels = channels;
                        desc.channel = ch;
                        desc.bandIdx = b;
                        desc.numBands = numBands;
                        desc.freqHz = st.smoothFreqHz;
                        desc.phase = st.phase;
                        desc.constAmp = 0.48f * st.smoothAmp;
                        desc.envAmp = 0.52f;
                        desc.env = st.history.data();
                        desc.envCount = st.history.size();
                        desc.intensity = ((channels > 2) ? (0.28f + 0.72f * st.smoothAmp) : (0.52f + 0.48f * st.smoothAmp)) *
                                (0.72f + 0.28f * densityScale);
                        desc.densityScale = densityScale;
                        desc.cyclesSlope = 11.0f;
                        desc.highFreqAtten = 0.20f;
                        desc.multiChBandOffsetScale = 0.006f;
                        renderer.drawWave(desc);
                    }
                }

                // Half-res optical neon glow + HDR tone-mapped transparent RGBA matching the static thumbnail.
                renderer.compositeToRgba(rgba);

                implPtr->mailbox.publishFrame(rgba.data(), rgba.size(), dim, dim);

                nextTick += frameInterval;
                const auto now = std::chrono::steady_clock::now();
                if (now < nextTick) {
                    implPtr->mailbox.waitPacedUntil(nextTick);
                } else if (now > nextTick + std::chrono::milliseconds(100)) {
                    nextTick = now;
                }
            }

            implPtr->mailbox.markStopped();
        });
        return true;
    } catch (...) {
        stop();
        return false;
    }
}

void AudioPreviewStream::stop() {
    if (impl_) {
        impl_->stop();
    }
}

bool AudioPreviewStream::isRunning() const {
    return impl_ && impl_->mailbox.isRunning();
}

bool AudioPreviewStream::takeLatestFrame(std::vector<uint8_t>& outRgba, int& outW, int& outH) {
    return impl_ && impl_->mailbox.takeLatestFrame(outRgba, outW, outH);
}

void AudioPreviewStream::setVolume(const float volume01) {
    if (impl_) {
        impl_->volume01.store(std::clamp(volume01, 0.0f, 1.0f), std::memory_order_release);
    }
}

}  // namespace media
