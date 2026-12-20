#include "media_decode.h"

#include <algorithm>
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

std::string utf8FromPath(const std::filesystem::path& path) {
    const std::u8string u8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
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
    return "file:" + utf8FromPath(fullPath);
}

struct InterruptState {
    std::chrono::steady_clock::time_point deadline{};
    bool hasDeadline = false;
    const std::function<bool()>* isCancelled = nullptr;
    const std::atomic<bool>* stopFlag = nullptr;

    bool shouldAbort() const {
        if (stopFlag != nullptr && stopFlag->load(std::memory_order_acquire)) return true;
        if (isCancelled != nullptr && *isCancelled && (*isCancelled)()) return true;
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
    ~FormatGuard() {
        if (ctx != nullptr) {
            avformat_close_input(&ctx);
        }
    }
};

struct CodecGuard {
    AVCodecContext* ctx = nullptr;
    ~CodecGuard() {
        if (ctx != nullptr) {
            avcodec_free_context(&ctx);
        }
    }
};

struct FrameGuard {
    AVFrame* frame = nullptr;
    FrameGuard() : frame(av_frame_alloc()) {}
    ~FrameGuard() {
        if (frame != nullptr) {
            av_frame_free(&frame);
        }
    }
};

struct PacketGuard {
    AVPacket* pkt = nullptr;
    PacketGuard() : pkt(av_packet_alloc()) {}
    ~PacketGuard() {
        if (pkt != nullptr) {
            av_packet_free(&pkt);
        }
    }
};

struct SwsGuard {
    SwsContext* ctx = nullptr;
    ~SwsGuard() {
        if (ctx != nullptr) {
            sws_freeContext(ctx);
        }
    }
};

struct SwrGuard {
    SwrContext* ctx = nullptr;
    ~SwrGuard() {
        if (ctx != nullptr) {
            swr_free(&ctx);
        }
    }
};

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
        InterruptState interrupt;
        interrupt.hasDeadline = true;
        interrupt.deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(std::clamp(timeoutMs, 500, 30000));
        interrupt.isCancelled = &isCancelled;

        FormatGuard fmt;
        if (!openInputWithInterrupt(fmt, makeFileProtocolUrl(fullVideo), interrupt, 2 * AV_TIME_BASE, 2 * 1024 * 1024)) {
            return out;
        }

        const int videoIdx = findBestVideoStreamIndex(fmt.ctx);
        if (videoIdx < 0) return out;

        AVStream* stream = fmt.ctx->streams[videoIdx];
        const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
        if (decoder == nullptr) {
            std::fprintf(stderr, "epsydo: unsupported video codec '%s' in %s\n",
                    avcodec_get_name(stream->codecpar->codec_id), utf8FromPath(fullVideo).c_str());
            return out;
        }

        CodecGuard codec;
        codec.ctx = avcodec_alloc_context3(decoder);
        if (codec.ctx == nullptr) return out;
        if (avcodec_parameters_to_context(codec.ctx, stream->codecpar) < 0) return out;
        codec.ctx->thread_count = 2;
        codec.ctx->flags2 |= AV_CODEC_FLAG2_FAST;
        if (avcodec_open2(codec.ctx, decoder, nullptr) < 0) return out;

        // Disable non-video streams so av_read_frame skips unnecessary demuxing.
        for (unsigned int i = 0; i < fmt.ctx->nb_streams; i++) {
            if (static_cast<int>(i) != videoIdx && fmt.ctx->streams[i] != nullptr) {
                fmt.ctx->streams[i]->discard = AVDISCARD_ALL;
            }
        }

        PacketGuard pkt;
        FrameGuard frame;
        if (pkt.pkt == nullptr || frame.frame == nullptr) return out;

        auto decodeOneFrame = [&](const int maxPackets) -> bool {
            int packetsRead = 0;
            while (packetsRead < maxPackets && !interrupt.shouldAbort()) {
                const int r = av_read_frame(fmt.ctx, pkt.pkt);
                if (r < 0) break;
                if (pkt.pkt->stream_index != videoIdx) {
                    av_packet_unref(pkt.pkt);
                    continue;
                }
                packetsRead++;
                const int sendRes = avcodec_send_packet(codec.ctx, pkt.pkt);
                av_packet_unref(pkt.pkt);
                if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) {
                    continue;
                }
                const int recvRes = avcodec_receive_frame(codec.ctx, frame.frame);
                if (recvRes == 0 && frame.frame->width > 0 && frame.frame->height > 0) {
                    return true;
                }
            }
            if (interrupt.shouldAbort()) return false;
            // Flush decoder in case a short clip buffered its only frame.
            avcodec_send_packet(codec.ctx, nullptr);
            return avcodec_receive_frame(codec.ctx, frame.frame) == 0 &&
                   frame.frame->width > 0 && frame.frame->height > 0;
        };

        bool gotFrame = false;
        // Seek to ~1.0s (or 25% into very short clips) so thumbnails skip initial black fade-ins.
        int64_t seekTargetUs = AV_TIME_BASE;
        if (fmt.ctx->duration > 0 && fmt.ctx->duration < 4 * AV_TIME_BASE) {
            seekTargetUs = fmt.ctx->duration / 4;
        }
        if (seekTargetUs > 0) {
            const int64_t startTs = (fmt.ctx->start_time != AV_NOPTS_VALUE) ? fmt.ctx->start_time : 0;
            if (av_seek_frame(fmt.ctx, -1, startTs + seekTargetUs, AVSEEK_FLAG_BACKWARD) >= 0) {
                avcodec_flush_buffers(codec.ctx);
                gotFrame = decodeOneFrame(120);
            }
        }
        if (!gotFrame && !interrupt.shouldAbort()) {
            const int64_t startTs = (fmt.ctx->start_time != AV_NOPTS_VALUE) ? fmt.ctx->start_time : 0;
            av_seek_frame(fmt.ctx, -1, startTs, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(codec.ctx);
            gotFrame = decodeOneFrame(120);
        }
        if (!gotFrame || interrupt.shouldAbort()) return out;

        const int cwDeg = getClockwiseRotationDegrees(stream, frame.frame);
        const AVRational sar = (frame.frame->sample_aspect_ratio.num > 0 && frame.frame->sample_aspect_ratio.den > 0)
                ? frame.frame->sample_aspect_ratio
                : stream->sample_aspect_ratio;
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

platform::AudioPcmData extractAudioPcm(
        const std::filesystem::path& audioPath,
        const double maxSeconds,
        const int targetSampleRate,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    platform::AudioPcmData out;
    try {
        if (audioPath.empty() || maxSeconds <= 0.0 || targetSampleRate < 8000) return out;
        if (isCancelled && isCancelled()) return out;

        ensureAvLogQuiet();
        const std::filesystem::path fullAudio = normalizeLocalPath(audioPath);
        if (!isReadableLocalFile(fullAudio)) return out;

        const int sr = std::clamp(targetSampleRate, 8000, 48000);
        const double clampedSec = std::clamp(maxSeconds, 1.0, 20.0);
        const size_t maxFrames = static_cast<size_t>(std::ceil(clampedSec * static_cast<double>(sr)));

        InterruptState interrupt;
        interrupt.hasDeadline = true;
        interrupt.deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(std::clamp(timeoutMs, 500, 30000));
        interrupt.isCancelled = &isCancelled;

        FormatGuard fmt;
        if (!openInputWithInterrupt(fmt, makeFileProtocolUrl(fullAudio), interrupt, 2 * AV_TIME_BASE, 1024 * 1024)) {
            return out;
        }

        const int audioIdx = av_find_best_stream(fmt.ctx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        if (audioIdx < 0) return out;

        AVStream* stream = fmt.ctx->streams[audioIdx];
        const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
        if (decoder == nullptr) {
            std::fprintf(stderr, "epsydo: unsupported audio codec '%s' in %s\n",
                    avcodec_get_name(stream->codecpar->codec_id), utf8FromPath(fullAudio).c_str());
            return out;
        }

        CodecGuard codec;
        codec.ctx = avcodec_alloc_context3(decoder);
        if (codec.ctx == nullptr) return out;
        if (avcodec_parameters_to_context(codec.ctx, stream->codecpar) < 0) return out;
        codec.ctx->thread_count = 1;
        if (avcodec_open2(codec.ctx, decoder, nullptr) < 0) return out;

        for (unsigned int i = 0; i < fmt.ctx->nb_streams; i++) {
            if (static_cast<int>(i) != audioIdx && fmt.ctx->streams[i] != nullptr) {
                fmt.ctx->streams[i]->discard = AVDISCARD_ALL;
            }
        }

        constexpr int kMaxExtractChannels = 16;
        const int inRate = (codec.ctx->sample_rate > 0) ? codec.ctx->sample_rate : sr;
        const int inCh = std::max(1, codec.ctx->ch_layout.nb_channels);
        const int outCh = std::min(inCh, kMaxExtractChannels);

        AVChannelLayout inLayout{};
        if (av_channel_layout_check(&codec.ctx->ch_layout) && codec.ctx->ch_layout.nb_channels > 0) {
            av_channel_layout_copy(&inLayout, &codec.ctx->ch_layout);
        } else {
            av_channel_layout_default(&inLayout, inCh);
        }

        // Resample 1-to-1 preserving every discrete channel without downmixing (handles 5.1, 7.1, 7.1.4, etc.).
        SwrGuard swr;
        const int swrAllocRes = swr_alloc_set_opts2(
                &swr.ctx,
                &inLayout, AV_SAMPLE_FMT_FLT, sr,
                &inLayout, codec.ctx->sample_fmt, inRate,
                0, nullptr);
        av_channel_layout_uninit(&inLayout);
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

        while (collectedFrames < maxFrames && !interrupt.shouldAbort()) {
            const int r = av_read_frame(fmt.ctx, pkt.pkt);
            if (r < 0) break;
            if (pkt.pkt->stream_index != audioIdx) {
                av_packet_unref(pkt.pkt);
                continue;
            }
            const int sendRes = avcodec_send_packet(codec.ctx, pkt.pkt);
            av_packet_unref(pkt.pkt);
            if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) continue;

            while (collectedFrames < maxFrames && !interrupt.shouldAbort()) {
                const int recvRes = avcodec_receive_frame(codec.ctx, frame.frame);
                if (recvRes != 0) break;
                appendResampled(const_cast<const uint8_t**>(frame.frame->extended_data), frame.frame->nb_samples);
            }
        }

        if (!interrupt.shouldAbort() && collectedFrames < maxFrames) {
            avcodec_send_packet(codec.ctx, nullptr);
            while (collectedFrames < maxFrames && avcodec_receive_frame(codec.ctx, frame.frame) == 0) {
                appendResampled(const_cast<const uint8_t**>(frame.frame->extended_data), frame.frame->nb_samples);
            }
            appendResampled(nullptr, 0);
        }

        if (interrupt.shouldAbort() || collectedFrames < 64u) {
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

struct VideoPreviewStream::Impl {
    std::mutex paceMutex;
    std::condition_variable paceCv;
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> running{false};

    std::mutex frameMutex;
    std::vector<uint8_t> latestFrame;
    int frameW = 0;
    int frameH = 0;
    bool hasNewFrame = false;

    std::thread worker;

    void stop() {
        stopRequested.store(true, std::memory_order_release);
        paceCv.notify_all();
        if (worker.joinable()) {
            worker.join();
        }
        {
            const std::lock_guard<std::mutex> lock(frameMutex);
            latestFrame.clear();
            latestFrame.shrink_to_fit();
            frameW = 0;
            frameH = 0;
            hasNewFrame = false;
        }
        running.store(false, std::memory_order_release);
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

        impl_->stopRequested.store(false, std::memory_order_release);
        impl_->running.store(true, std::memory_order_release);

        Impl* implPtr = impl_.get();
        const std::string url = makeFileProtocolUrl(fullVideo);

        impl_->worker = std::thread([implPtr, url, canvasW, canvasH, targetFps]() {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
            auto finish = [&]() {
                implPtr->running.store(false, std::memory_order_release);
            };

            InterruptState interrupt;
            interrupt.stopFlag = &implPtr->stopRequested;

            FormatGuard fmt;
            if (!openInputWithInterrupt(fmt, url, interrupt, 2 * AV_TIME_BASE, 2 * 1024 * 1024)) {
                finish();
                return;
            }

            const int videoIdx = findBestVideoStreamIndex(fmt.ctx);
            if (videoIdx < 0) {
                finish();
                return;
            }

            AVStream* stream = fmt.ctx->streams[videoIdx];
            const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
            if (decoder == nullptr) {
                std::fprintf(stderr, "epsydo: unsupported preview video codec '%s' in %s\n",
                        avcodec_get_name(stream->codecpar->codec_id), url.c_str());
                finish();
                return;
            }

            CodecGuard codec;
            codec.ctx = avcodec_alloc_context3(decoder);
            if (codec.ctx == nullptr ||
                avcodec_parameters_to_context(codec.ctx, stream->codecpar) < 0) {
                finish();
                return;
            }
            const unsigned int hwThreads = std::max(1u, std::thread::hardware_concurrency());
            codec.ctx->thread_count = static_cast<int>(std::min<unsigned int>(4u, hwThreads));
            codec.ctx->flags2 |= AV_CODEC_FLAG2_FAST;
            if (avcodec_open2(codec.ctx, decoder, nullptr) < 0) {
                finish();
                return;
            }

            for (unsigned int i = 0; i < fmt.ctx->nb_streams; i++) {
                if (static_cast<int>(i) != videoIdx && fmt.ctx->streams[i] != nullptr) {
                    fmt.ctx->streams[i]->discard = AVDISCARD_ALL;
                }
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

            const double tb = (stream->time_base.den > 0) ? av_q2d(stream->time_base) : (1.0 / 1000.0);
            double defaultFrameStep = 1.0 / static_cast<double>(targetFps);
            const AVRational avgRate = av_guess_frame_rate(fmt.ctx, stream, nullptr);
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

                const int cwDeg = getClockwiseRotationDegrees(stream, f);
                const bool swapDims = (cwDeg == 90 || cwDeg == 270);
                const AVRational sar = (f->sample_aspect_ratio.num > 0 && f->sample_aspect_ratio.den > 0)
                        ? f->sample_aspect_ratio
                        : stream->sample_aspect_ratio;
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
                        std::unique_lock<std::mutex> lk(implPtr->paceMutex);
                        implPtr->paceCv.wait_until(lk, targetTime, [implPtr]() {
                            return implPtr->stopRequested.load(std::memory_order_acquire);
                        });
                        if (implPtr->stopRequested.load(std::memory_order_acquire)) return false;
                    } else if (now > targetTime + std::chrono::milliseconds(300)) {
                        loopWallStart = now - std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                std::chrono::duration<double>(relSec));
                    }
                }

                {
                    const std::lock_guard<std::mutex> lock(implPtr->frameMutex);
                    if (implPtr->latestFrame.size() != canvasBytes) {
                        implPtr->latestFrame.resize(canvasBytes);
                    }
                    std::memcpy(implPtr->latestFrame.data(), canvasBuf.data(), canvasBytes);
                    implPtr->frameW = canvasW;
                    implPtr->frameH = canvasH;
                    implPtr->hasNewFrame = true;
                }

                framesInLoop++;
                nextEmitRelSec = relSec + targetStepSec;
                return true;
            };

            while (!implPtr->stopRequested.load(std::memory_order_acquire)) {
                const int r = av_read_frame(fmt.ctx, pkt.pkt);
                if (r == AVERROR_EOF) {
                    // Drain any buffered frames before looping back to start.
                    avcodec_send_packet(codec.ctx, nullptr);
                    while (!implPtr->stopRequested.load(std::memory_order_acquire) &&
                           avcodec_receive_frame(codec.ctx, frame.frame) == 0) {
                        if (!publishFrame(frame.frame)) break;
                    }
                    if (implPtr->stopRequested.load(std::memory_order_acquire) || framesInLoop == 0) {
                        break;
                    }
                    // Loop seamlessly back to start.
                    const int64_t startTs = (fmt.ctx->start_time != AV_NOPTS_VALUE) ? fmt.ctx->start_time : 0;
                    if (av_seek_frame(fmt.ctx, -1, startTs, AVSEEK_FLAG_BACKWARD) < 0) {
                        break;
                    }
                    avcodec_flush_buffers(codec.ctx);
                    firstPtsValid = false;
                    framesInLoop = 0;
                    continue;
                }
                if (r < 0) {
                    break;
                }
                if (pkt.pkt->stream_index != videoIdx) {
                    av_packet_unref(pkt.pkt);
                    continue;
                }
                const int sendRes = avcodec_send_packet(codec.ctx, pkt.pkt);
                av_packet_unref(pkt.pkt);
                if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) continue;

                while (!implPtr->stopRequested.load(std::memory_order_acquire)) {
                    const int recvRes = avcodec_receive_frame(codec.ctx, frame.frame);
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
    return impl_ && impl_->running.load(std::memory_order_acquire);
}

bool VideoPreviewStream::takeLatestFrame(std::vector<uint8_t>& outRgba, int& outWidth, int& outHeight) {
    if (!impl_) return false;
    const std::lock_guard<std::mutex> lock(impl_->frameMutex);
    if (!impl_->hasNewFrame || impl_->latestFrame.empty() || impl_->frameW <= 0 || impl_->frameH <= 0) {
        return false;
    }
    outRgba.swap(impl_->latestFrame);
    outWidth = impl_->frameW;
    outHeight = impl_->frameH;
    impl_->hasNewFrame = false;
    return true;
}

// ============================================================================
// AudioPreviewStream: in-process libav* + waveOut playback synced with live
// flowing glowing FFT sine waves (transparent RGBA, non-linear tapered ends).
// ============================================================================

namespace {

constexpr float kAudioTwoPi = 6.28318530718f;
constexpr float kAudioPi = 3.14159265359f;

void audioFftRadix2(std::vector<float>& re, std::vector<float>& im) {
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
        const float ang = -kAudioTwoPi / static_cast<float>(len);
        const float wLenRe = std::cos(ang);
        const float wLenIm = std::sin(ang);
        for (size_t i = 0; i < n; i += len) {
            float wRe = 1.0f;
            float wIm = 0.0f;
            const size_t half = len >> 1;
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
                const float nextWRe = wRe * wLenRe - wIm * wLenIm;
                wIm = wRe * wLenIm + wIm * wLenRe;
                wRe = nextWRe;
            }
        }
    }
}

float audioCatmullRom(const std::vector<float>& v, const float t) {
    if (v.empty()) return 0.0f;
    if (v.size() == 1) return v[0];
    const float clamped = std::clamp(t, 0.0f, static_cast<float>(v.size() - 1));
    const int i1 = static_cast<int>(std::floor(clamped));
    const int n = static_cast<int>(v.size());
    const int i0 = std::max(0, i1 - 1);
    const int i2 = std::min(n - 1, i1 + 1);
    const int i3 = std::min(n - 1, i1 + 2);
    const float f = clamped - static_cast<float>(i1);
    const float p0 = v[i0], p1 = v[i1], p2 = v[i2], p3 = v[i3];
    const float f2 = f * f;
    const float f3 = f2 * f;
    return 0.5f * ((2.0f * p1) +
            (-p0 + p2) * f +
            (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * f2 +
            (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * f3);
}

void drawAudioCurveColumnWise(
        std::vector<float>& rgbBuf,
        const int w,
        const int h,
        const int xStart,
        const std::vector<float>& ys,
        const float halfThickness,
        const float r,
        const float g,
        const float b) {
    if (ys.size() < 2) return;
    const float pad = halfThickness + 1.5f;
    for (size_t i = 0; i < ys.size(); i++) {
        const int x = xStart + static_cast<int>(i);
        if (x < 0 || x >= w) continue;
        const float yc = ys[i];
        const float yPrev = (i > 0) ? ys[i - 1] : yc;
        const float yNext = (i + 1 < ys.size()) ? ys[i + 1] : yc;
        const float slope = 0.5f * (yNext - yPrev);
        const float invNorm = 1.0f / std::sqrt(1.0f + slope * slope);
        const float ySpan = pad * std::sqrt(1.0f + slope * slope);

        const int y0 = std::max(0, static_cast<int>(std::floor(yc - ySpan)));
        const int y1 = std::min(h - 1, static_cast<int>(std::ceil(yc + ySpan)));
        for (int y = y0; y <= y1; y++) {
            const float dist = std::abs((static_cast<float>(y) + 0.5f) - yc) * invNorm;
            const float cov = std::clamp(halfThickness + 0.75f - dist, 0.0f, 1.0f);
            if (cov <= 0.0f) continue;
            const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            rgbBuf[idx + 0] += r * cov;
            rgbBuf[idx + 1] += g * cov;
            rgbBuf[idx + 2] += b * cov;
        }
    }
}

void downsample2xRgbReuse(
        const std::vector<float>& src, const int w, const int h,
        std::vector<float>& dst, int& outW, int& outH) {
    outW = std::max(1, w / 2);
    outH = std::max(1, h / 2);
    dst.resize(static_cast<size_t>(outW) * static_cast<size_t>(outH) * 3u);
    for (int y = 0; y < outH; y++) {
        const int sy0 = std::min(h - 1, y * 2);
        const int sy1 = std::min(h - 1, sy0 + 1);
        for (int x = 0; x < outW; x++) {
            const int sx0 = std::min(w - 1, x * 2);
            const int sx1 = std::min(w - 1, sx0 + 1);
            const size_t i00 = (static_cast<size_t>(sy0) * static_cast<size_t>(w) + static_cast<size_t>(sx0)) * 3u;
            const size_t i10 = (static_cast<size_t>(sy0) * static_cast<size_t>(w) + static_cast<size_t>(sx1)) * 3u;
            const size_t i01 = (static_cast<size_t>(sy1) * static_cast<size_t>(w) + static_cast<size_t>(sx0)) * 3u;
            const size_t i11 = (static_cast<size_t>(sy1) * static_cast<size_t>(w) + static_cast<size_t>(sx1)) * 3u;
            const size_t di = (static_cast<size_t>(y) * static_cast<size_t>(outW) + static_cast<size_t>(x)) * 3u;
            dst[di + 0] = 0.25f * (src[i00 + 0] + src[i10 + 0] + src[i01 + 0] + src[i11 + 0]);
            dst[di + 1] = 0.25f * (src[i00 + 1] + src[i10 + 1] + src[i01 + 1] + src[i11 + 1]);
            dst[di + 2] = 0.25f * (src[i00 + 2] + src[i10 + 2] + src[i01 + 2] + src[i11 + 2]);
        }
    }
}

void gaussianBlurRgbReuse(
        const std::vector<float>& src, const int w, const int h, const int radius,
        std::vector<float>& tmp, std::vector<float>& dst) {
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h) * 3u;
    if (radius <= 0 || w <= 0 || h <= 0) {
        dst = src;
        return;
    }
    const float sigma = std::max(0.8f, static_cast<float>(radius) * 0.48f);
    std::vector<float> k(static_cast<size_t>(radius) * 2u + 1u);
    float sum = 0.0f;
    for (int i = -radius; i <= radius; i++) {
        const float v = std::exp(-0.5f * static_cast<float>(i * i) / (sigma * sigma));
        k[static_cast<size_t>(i + radius)] = v;
        sum += v;
    }
    for (float& v : k) v /= sum;

    tmp.assign(n, 0.0f);
    for (int y = 0; y < h; y++) {
        const size_t rowBase = static_cast<size_t>(y) * static_cast<size_t>(w) * 3u;
        for (int x = 0; x < w; x++) {
            float sr = 0.0f, sg = 0.0f, sb = 0.0f;
            for (int dx = -radius; dx <= radius; dx++) {
                const int sx = std::clamp(x + dx, 0, w - 1);
                const float wt = k[static_cast<size_t>(dx + radius)];
                const size_t si = rowBase + static_cast<size_t>(sx) * 3u;
                sr += src[si + 0] * wt;
                sg += src[si + 1] * wt;
                sb += src[si + 2] * wt;
            }
            const size_t di = rowBase + static_cast<size_t>(x) * 3u;
            tmp[di + 0] = sr;
            tmp[di + 1] = sg;
            tmp[di + 2] = sb;
        }
    }

    dst.assign(n, 0.0f);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float sr = 0.0f, sg = 0.0f, sb = 0.0f;
            for (int dy = -radius; dy <= radius; dy++) {
                const int sy = std::clamp(y + dy, 0, h - 1);
                const float wt = k[static_cast<size_t>(dy + radius)];
                const size_t si = (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
                sr += tmp[si + 0] * wt;
                sg += tmp[si + 1] * wt;
                sb += tmp[si + 2] * wt;
            }
            const size_t di = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 3u;
            dst[di + 0] = sr;
            dst[di + 1] = sg;
            dst[di + 2] = sb;
        }
    }
}

const std::vector<uint8_t>& audioLinearToSrgbLut() {
    static const std::vector<uint8_t> lut = []() {
        constexpr size_t kN = 4096;
        std::vector<uint8_t> t(kN + 1u);
        for (size_t i = 0; i <= kN; i++) {
            const float lin = static_cast<float>(i) / static_cast<float>(kN);
            const float s = (lin <= 0.0031308f)
                    ? (12.92f * lin)
                    : (1.055f * std::pow(lin, 1.0f / 2.4f) - 0.055f);
            t[i] = static_cast<uint8_t>(std::clamp(std::lround(s * 255.0f), 0l, 255l));
        }
        return t;
    }();
    return lut;
}

inline uint8_t audioLinearToSrgbByte(const float lin, const std::vector<uint8_t>& lut) {
    if (lin <= 0.0f) return 0;
    if (lin >= 1.0f) return 255;
    return lut[static_cast<size_t>(lin * 4096.0f + 0.5f)];
}

}  // namespace

struct AudioPreviewStream::Impl {
    static constexpr int kPlaybackRate = 44100;
    static constexpr size_t kRingFrames = 44100u * 4u;  // 4 seconds per discrete channel
    static constexpr int kMaxVisChannels = 16;

    std::atomic<bool> stopRequested{false};
    std::atomic<bool> running{false};
    std::atomic<int> displayChannels{0};  // 1..16 discrete channels (0 until stream opened)

    std::mutex paceMutex;
    std::condition_variable paceCv;

    std::mutex ringMutex;
    std::vector<std::vector<float>> ringCh;  // [channel][ringFrame]
    int64_t ringWriteSample = 0;  // total monotonic frames pushed so far

#ifdef _WIN32
    std::mutex waveOutMutex;
    HWAVEOUT hWaveOut = nullptr;
    HANDLE waveEvent = nullptr;
#endif

    std::mutex frameMutex;
    std::vector<uint8_t> latestFrame;
    int frameW = 0;
    int frameH = 0;
    bool hasNewFrame = false;

    std::thread audioThread;
    std::thread renderThread;

    void stop() {
        stopRequested.store(true, std::memory_order_release);
        paceCv.notify_all();
#ifdef _WIN32
        {
            const std::lock_guard<std::mutex> lock(waveOutMutex);
            if (hWaveOut != nullptr) {
                waveOutReset(hWaveOut);
            }
            if (waveEvent != nullptr) {
                SetEvent(waveEvent);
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
            if (waveEvent != nullptr) {
                CloseHandle(waveEvent);
                waveEvent = nullptr;
            }
        }
#endif
        {
            const std::lock_guard<std::mutex> lock(ringMutex);
            ringCh.clear();
            ringWriteSample = 0;
        }
        {
            const std::lock_guard<std::mutex> lock(frameMutex);
            latestFrame.clear();
            latestFrame.shrink_to_fit();
            frameW = 0;
            frameH = 0;
            hasNewFrame = false;
        }
        running.store(false, std::memory_order_release);
    }

    int64_t queryAudibleSample(const std::chrono::steady_clock::time_point& startWall, const bool usingWaveOut) {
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
#endif
        const double elapsedSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - startWall).count();
        return static_cast<int64_t>(std::max(0.0, elapsedSec * static_cast<double>(kPlaybackRate)));
    }

    ~Impl() {
        stop();
    }
};

AudioPreviewStream::AudioPreviewStream() : impl_(std::make_unique<Impl>()) {}
AudioPreviewStream::~AudioPreviewStream() = default;

bool AudioPreviewStream::start(const std::filesystem::path& audioPath, const int frameDim, const int fps) {
    try {
        stop();
        if (audioPath.empty()) return false;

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

        impl_->stopRequested.store(false, std::memory_order_release);
        impl_->running.store(true, std::memory_order_release);
        impl_->displayChannels.store(0, std::memory_order_release);

        Impl* implPtr = impl_.get();
        const std::string url = makeFileProtocolUrl(fullAudio);
        const auto startWall = std::chrono::steady_clock::now();
        auto waveOutReady = std::make_shared<std::atomic<bool>>(false);

        // Thread 1: Decode audio in-process via libav*, preserving ALL discrete channels (up to 16)
        // in the visualizer ring buffer while playing stereo downmix (with LFE mixed in) via waveOut.
        impl_->audioThread = std::thread([implPtr, url, waveOutReady]() {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
#endif
            auto finishAudio = [&]() {
                implPtr->stopRequested.store(true, std::memory_order_release);
                implPtr->paceCv.notify_all();
            };

            InterruptState interrupt;
            interrupt.stopFlag = &implPtr->stopRequested;

            FormatGuard fmt;
            if (!openInputWithInterrupt(fmt, url, interrupt, 2 * AV_TIME_BASE, 1024 * 1024)) {
                finishAudio();
                return;
            }

            const int audioIdx = av_find_best_stream(fmt.ctx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
            if (audioIdx < 0) {
                finishAudio();
                return;
            }

            AVStream* stream = fmt.ctx->streams[audioIdx];
            const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
            if (decoder == nullptr) {
                std::fprintf(stderr, "epsydo: unsupported preview audio codec '%s' in %s\n",
                        avcodec_get_name(stream->codecpar->codec_id), url.c_str());
                finishAudio();
                return;
            }

            CodecGuard codec;
            codec.ctx = avcodec_alloc_context3(decoder);
            if (codec.ctx == nullptr ||
                avcodec_parameters_to_context(codec.ctx, stream->codecpar) < 0) {
                finishAudio();
                return;
            }
            codec.ctx->thread_count = 1;
            if (avcodec_open2(codec.ctx, decoder, nullptr) < 0) {
                finishAudio();
                return;
            }

            for (unsigned int i = 0; i < fmt.ctx->nb_streams; i++) {
                if (static_cast<int>(i) != audioIdx && fmt.ctx->streams[i] != nullptr) {
                    fmt.ctx->streams[i]->discard = AVDISCARD_ALL;
                }
            }

            const int inRate = (codec.ctx->sample_rate > 0) ? codec.ctx->sample_rate : Impl::kPlaybackRate;
            const int inCh = std::max(1, codec.ctx->ch_layout.nb_channels);
            const int visCh = std::min(inCh, Impl::kMaxVisChannels);

            {
                const std::lock_guard<std::mutex> lock(implPtr->ringMutex);
                implPtr->ringCh.assign(static_cast<size_t>(visCh), std::vector<float>(Impl::kRingFrames, 0.0f));
                implPtr->ringWriteSample = 0;
            }
            implPtr->displayChannels.store(visCh, std::memory_order_release);

            AVChannelLayout inLayout{};
            if (av_channel_layout_check(&codec.ctx->ch_layout) && codec.ctx->ch_layout.nb_channels > 0) {
                av_channel_layout_copy(&inLayout, &codec.ctx->ch_layout);
            } else {
                av_channel_layout_default(&inLayout, inCh);
            }

            // Stage 1 resampler: inRate -> 44100 Hz float32 preserving ALL discrete channels 1-to-1.
            SwrGuard swrVis;
            const int swrVisRes = swr_alloc_set_opts2(
                    &swrVis.ctx,
                    &inLayout, AV_SAMPLE_FMT_FLT, Impl::kPlaybackRate,
                    &inLayout, codec.ctx->sample_fmt, inRate,
                    0, nullptr);
            if (swrVisRes < 0 || swrVis.ctx == nullptr || swr_init(swrVis.ctx) < 0) {
                av_channel_layout_uninit(&inLayout);
                finishAudio();
                return;
            }

            // Stage 2 (for >2ch): same-rate 44100 -> 44100 stereo downmix WITH LFE mixed in (lfe_mix_level=0.65).
            // Falls back gracefully to even/odd channel folding for exotic/unmapped layouts (e.g., 12ch/16ch).
            SwrGuard swrDownmix;
            bool useSwrDownmix = false;
            if (inCh > 2) {
                AVChannelLayout stereoLayout{};
                av_channel_layout_default(&stereoLayout, 2);
                if (swr_alloc_set_opts2(
                        &swrDownmix.ctx,
                        &stereoLayout, AV_SAMPLE_FMT_S16, Impl::kPlaybackRate,
                        &inLayout, AV_SAMPLE_FMT_FLT, Impl::kPlaybackRate,
                        0, nullptr) >= 0 && swrDownmix.ctx != nullptr) {
                    av_opt_set_double(swrDownmix.ctx, "lfe_mix_level", 0.65, 0);
                    if (swr_init(swrDownmix.ctx) >= 0) {
                        useSwrDownmix = true;
                    } else {
                        swr_free(&swrDownmix.ctx);
                    }
                }
                av_channel_layout_uninit(&stereoLayout);
            }
            av_channel_layout_uninit(&inLayout);

            PacketGuard pkt;
            FrameGuard frame;
            if (pkt.pkt == nullptr || frame.frame == nullptr) {
                finishAudio();
                return;
            }

            constexpr size_t kChunkFrames = 1764u;  // 40 ms @ 44100 Hz
            constexpr size_t kNumBufs = 6u;
            std::vector<std::vector<int16_t>> pcmBufs(kNumBufs, std::vector<int16_t>(kChunkFrames * 2u, 0));
            size_t nextBufIdx = 0;
            bool waveOpenOk = false;

#ifdef _WIN32
            WAVEHDR hdrs[kNumBufs]{};
            HANDLE doneEvt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            HWAVEOUT localOut = nullptr;
            if (doneEvt != nullptr) {
                WAVEFORMATEX wfx{};
                wfx.wFormatTag = WAVE_FORMAT_PCM;
                wfx.nChannels = 2;
                wfx.nSamplesPerSec = Impl::kPlaybackRate;
                wfx.wBitsPerSample = 16;
                wfx.nBlockAlign = 4;
                wfx.nAvgBytesPerSec = Impl::kPlaybackRate * 4;
                if (waveOutOpen(&localOut, WAVE_MAPPER, &wfx,
                        reinterpret_cast<DWORD_PTR>(doneEvt), 0, CALLBACK_EVENT) == MMSYSERR_NOERROR) {
                    const std::lock_guard<std::mutex> lock(implPtr->waveOutMutex);
                    implPtr->hWaveOut = localOut;
                    implPtr->waveEvent = doneEvt;
                    waveOpenOk = true;
                    waveOutReady->store(true, std::memory_order_release);
                    for (size_t i = 0; i < kNumBufs; i++) {
                        hdrs[i].lpData = reinterpret_cast<LPSTR>(pcmBufs[i].data());
                        hdrs[i].dwBufferLength = static_cast<DWORD>(kChunkFrames * 2u * sizeof(int16_t));
                        waveOutPrepareHeader(localOut, &hdrs[i], sizeof(WAVEHDR));
                        hdrs[i].dwFlags |= WHDR_DONE;
                    }
                } else {
                    CloseHandle(doneEvt);
                    doneEvt = nullptr;
                }
            }
#endif

            std::vector<float> pendingMulti;
            pendingMulti.reserve(kChunkFrames * static_cast<size_t>(inCh) * 4u);
            std::vector<float> resampScratch;
            std::vector<int16_t> stereoScratch(kChunkFrames * 2u);
            int64_t totalSentFrames = 0;
            constexpr int64_t kFadeInFrames = 2205;  // 50 ms smooth click-free fade-in
            const auto wallFallbackStart = std::chrono::steady_clock::now();

            auto floatToS16 = [](const float x) -> int16_t {
                const float c = std::clamp(x, -1.0f, 1.0f);
                return static_cast<int16_t>(std::lround(c * 32767.0f));
            };

            auto submitMultiChunk = [&](const float* multiF32, const size_t frames) -> bool {
                if (frames == 0 || implPtr->stopRequested.load(std::memory_order_acquire)) return false;

                // Wait for the next waveOut buffer slot to be free (or pace in silent fallback mode).
#ifdef _WIN32
                if (waveOpenOk) {
                    while (!implPtr->stopRequested.load(std::memory_order_acquire) &&
                           (hdrs[nextBufIdx].dwFlags & WHDR_DONE) == 0) {
                        WaitForSingleObject(doneEvt, 15);
                    }
                    if (implPtr->stopRequested.load(std::memory_order_acquire)) return false;
                } else
#endif
                {
                    const auto target = wallFallbackStart +
                            std::chrono::microseconds((totalSentFrames * 1000000LL) / Impl::kPlaybackRate);
                    if (std::chrono::steady_clock::now() < target) {
                        std::unique_lock<std::mutex> lk(implPtr->paceMutex);
                        implPtr->paceCv.wait_until(lk, target, [implPtr]() {
                            return implPtr->stopRequested.load(std::memory_order_acquire);
                        });
                    }
                    if (implPtr->stopRequested.load(std::memory_order_acquire)) return false;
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

                // Apply click-free 50 ms fade-in and mirror ALL discrete channels into the visualizer ring buffer.
                {
                    const std::lock_guard<std::mutex> lock(implPtr->ringMutex);
                    int64_t wPos = implPtr->ringWriteSample;
                    for (size_t i = 0; i < frames; i++) {
                        float gain = 1.0f;
                        const int64_t sampleIdx = totalSentFrames + static_cast<int64_t>(i);
                        if (sampleIdx < kFadeInFrames) {
                            const float t = static_cast<float>(sampleIdx) / static_cast<float>(kFadeInFrames);
                            gain = 0.5f - 0.5f * std::cos(kAudioPi * t);
                        }
                        dstBuf[i * 2u + 0] = static_cast<int16_t>(std::lround(static_cast<float>(stereoScratch[i * 2u + 0]) * gain));
                        dstBuf[i * 2u + 1] = static_cast<int16_t>(std::lround(static_cast<float>(stereoScratch[i * 2u + 1]) * gain));

                        const size_t ri = static_cast<size_t>(wPos % static_cast<int64_t>(Impl::kRingFrames));
                        const float* fp = multiF32 + i * static_cast<size_t>(inCh);
                        for (int c = 0; c < visCh; c++) {
                            implPtr->ringCh[static_cast<size_t>(c)][ri] = fp[c] * gain;
                        }
                        wPos++;
                    }
                    implPtr->ringWriteSample = wPos;
                }
                totalSentFrames += static_cast<int64_t>(frames);

#ifdef _WIN32
                if (waveOpenOk) {
                    hdrs[nextBufIdx].dwBufferLength = static_cast<DWORD>(frames * 2u * sizeof(int16_t));
                    hdrs[nextBufIdx].dwFlags &= ~WHDR_DONE;
                    waveOutWrite(localOut, &hdrs[nextBufIdx], sizeof(WAVEHDR));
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
            while (!implPtr->stopRequested.load(std::memory_order_acquire)) {
                const int r = av_read_frame(fmt.ctx, pkt.pkt);
                if (r == AVERROR_EOF) {
                    avcodec_send_packet(codec.ctx, nullptr);
                    while (!implPtr->stopRequested.load(std::memory_order_acquire) &&
                           avcodec_receive_frame(codec.ctx, frame.frame) == 0) {
                        if (!pushResampled(const_cast<const uint8_t**>(frame.frame->extended_data), frame.frame->nb_samples)) {
                            break;
                        }
                    }
                    pushResampled(nullptr, 0);
                    if (implPtr->stopRequested.load(std::memory_order_acquire) || decodedPacketsThisLoop == 0) {
                        break;
                    }
                    const int64_t startTs = (fmt.ctx->start_time != AV_NOPTS_VALUE) ? fmt.ctx->start_time : 0;
                    if (av_seek_frame(fmt.ctx, -1, startTs, AVSEEK_FLAG_BACKWARD) < 0) {
                        break;
                    }
                    avcodec_flush_buffers(codec.ctx);
                    decodedPacketsThisLoop = 0;
                    continue;
                }
                if (r < 0) break;
                if (pkt.pkt->stream_index != audioIdx) {
                    av_packet_unref(pkt.pkt);
                    continue;
                }
                decodedPacketsThisLoop++;
                const int sendRes = avcodec_send_packet(codec.ctx, pkt.pkt);
                av_packet_unref(pkt.pkt);
                if (sendRes < 0 && sendRes != AVERROR(EAGAIN)) continue;

                while (!implPtr->stopRequested.load(std::memory_order_acquire)) {
                    const int recvRes = avcodec_receive_frame(codec.ctx, frame.frame);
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
                }
                if (toClose != nullptr) {
                    waveOutReset(toClose);
                    for (size_t i = 0; i < kNumBufs; i++) {
                        waveOutUnprepareHeader(toClose, &hdrs[i], sizeof(WAVEHDR));
                    }
                    waveOutClose(toClose);
                }
            }
#endif
            finishAudio();
        });

        // Thread 2: Real-time 30fps flowing FFT sine-wave visualizer synced to exact audible sample position.
        // Supports ANY channel layout (mono, stereo, 5.1, 7.1, 7.1.4 Atmos, up to 16 discrete channels).
        impl_->renderThread = std::thread([implPtr, dim, targetFps, startWall, waveOutReady]() {
#ifdef _WIN32
            SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
            constexpr size_t kFftSize = 2048u;
            constexpr size_t kHalfFft = kFftSize / 2u;
            constexpr size_t kHistSlices = 24u;
            const float binHz = static_cast<float>(Impl::kPlaybackRate) / static_cast<float>(kFftSize);

            std::vector<float> hann(kFftSize);
            for (size_t i = 0; i < kFftSize; i++) {
                hann[i] = 0.5f * (1.0f - std::cos(kAudioTwoPi * static_cast<float>(i) / static_cast<float>(kFftSize - 1u)));
            }

            struct FreqBand { float lowHz; float highHz; };
            static constexpr FreqBand kStereoBands[4] = {
                {30.0f, 160.0f},
                {160.0f, 600.0f},
                {600.0f, 2200.0f},
                {2200.0f, 7500.0f},
            };
            static constexpr FreqBand kMonoBands[6] = {
                {30.0f, 110.0f},
                {110.0f, 280.0f},
                {280.0f, 700.0f},
                {700.0f, 1600.0f},
                {1600.0f, 3600.0f},
                {3600.0f, 7500.0f},
            };
            static constexpr FreqBand kQuadBands[2] = {
                {25.0f, 450.0f},
                {450.0f, 7500.0f},
            };
            static constexpr FreqBand kFullRangeBand[1] = {
                {25.0f, 7500.0f},
            };

            struct Rgb { float r, g, b; };
            static constexpr Rgb kLeftPalette[4] = {
                {0.18f, 0.44f, 1.00f},
                {0.08f, 0.74f, 1.00f},
                {0.14f, 0.96f, 0.90f},
                {0.58f, 0.96f, 1.00f},
            };
            static constexpr Rgb kRightPalette[4] = {
                {0.64f, 0.26f, 1.00f},  // Electric Violet (bass)
                {1.00f, 0.20f, 0.66f},  // Neon Magenta (low-mid)
                {1.00f, 0.38f, 0.48f},  // Hot Coral Rose (mid)
                {1.00f, 0.68f, 0.30f},  // Warm Neon Amber (treble)
            };
            static constexpr Rgb kMonoPalette[6] = {
                {0.34f, 0.26f, 1.00f},
                {0.14f, 0.56f, 1.00f},
                {0.08f, 0.86f, 1.00f},
                {0.20f, 0.98f, 0.78f},
                {0.78f, 0.34f, 1.00f},
                {1.00f, 0.28f, 0.66f},
            };
            // Curated 16-channel vivid neon palette (distinct per-speaker hues for 5.1, 7.1, 7.1.4, 16ch).
            static constexpr Rgb kMultiChPalette[16] = {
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
            };

            struct BandAnimState {
                float smoothAmp = 0.06f;
                float smoothFreqHz = 220.0f;
                float phase = 0.0f;
                std::vector<float> history;
            };

            // Up to 16 channels x up to 6 bands (only active channels/bands are evaluated each frame).
            std::vector<std::vector<BandAnimState>> states(
                    static_cast<size_t>(Impl::kMaxVisChannels), std::vector<BandAnimState>(6u));
            for (int c = 0; c < Impl::kMaxVisChannels; c++) {
                for (int b = 0; b < 6; b++) {
                    auto& st = states[static_cast<size_t>(c)][static_cast<size_t>(b)];
                    st.phase = static_cast<float>(c) * 1.13f + static_cast<float>(b) * 0.87f;
                    st.history.assign(kHistSlices, 0.06f);
                }
            }

            std::vector<float> re(kFftSize);
            std::vector<float> im(kFftSize);
            std::vector<std::vector<float>> chWins;

            const float baseCenterY = static_cast<float>(dim) * 0.48f;
            const float marginX = static_cast<float>(dim) * 0.02f;
            const float spanW = static_cast<float>(dim) - 2.0f * marginX;
            const int xStart = std::max(0, static_cast<int>(std::floor(marginX)));
            const int xEnd = std::min(dim - 1, static_cast<int>(std::ceil(marginX + spanW)));
            const size_t xCount = static_cast<size_t>(std::max(0, xEnd - xStart + 1));
            const float maxVisualAmp = static_cast<float>(dim) * 0.36f;

            // Precompute non-linear bell taper to 0 at both ends once per stream!
            std::vector<float> uTable(xCount);
            std::vector<float> taperTable(xCount);
            for (size_t i = 0; i < xCount; i++) {
                const float x = static_cast<float>(xStart + static_cast<int>(i)) + 0.5f;
                const float u = std::clamp((x - marginX) / std::max(1.0f, spanW), 0.0f, 1.0f);
                uTable[i] = u;
                const float sinPiU = std::sin(kAudioPi * u);
                taperTable[i] = std::pow(std::max(0.0f, sinPiU), 1.65f);
            }

            const float logMinHz = std::log(30.0f);
            const float logMaxHz = std::log(7500.0f);
            const float invLogSpan = 1.0f / (logMaxHz - logMinHz);
            const auto& toSrgb = audioLinearToSrgbLut();

            std::vector<float> coreBuf(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 3u, 0.0f);
            std::vector<float> halfCore;
            std::vector<float> blurTmp;
            std::vector<float> tightGlow;
            std::vector<float> wideGlow;
            std::vector<float> ys(xCount);
            std::vector<uint8_t> rgba(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 0);

            const auto frameInterval = std::chrono::microseconds(1000000LL / targetFps);
            const float dt = 1.0f / static_cast<float>(targetFps);
            auto nextTick = std::chrono::steady_clock::now();
            float agcPeak = 0.85f;
            int64_t lastSamplePos = -1;

            while (!implPtr->stopRequested.load(std::memory_order_acquire)) {
                const int channels = implPtr->displayChannels.load(std::memory_order_acquire);
                int64_t written = 0;
                {
                    const std::lock_guard<std::mutex> lock(implPtr->ringMutex);
                    written = implPtr->ringWriteSample;
                }
                if (channels <= 0 || written < static_cast<int64_t>(kFftSize)) {
                    std::unique_lock<std::mutex> lk(implPtr->paceMutex);
                    implPtr->paceCv.wait_for(lk, std::chrono::milliseconds(12), [implPtr]() {
                        return implPtr->stopRequested.load(std::memory_order_acquire);
                    });
                    nextTick = std::chrono::steady_clock::now();
                    continue;
                }

                if (static_cast<int>(chWins.size()) != channels) {
                    chWins.assign(static_cast<size_t>(channels), std::vector<float>(kFftSize, 0.0f));
                }

                // Read the exact 2048-sample audio window centered at the audible playback cursor for ALL channels.
                const bool useWo = waveOutReady->load(std::memory_order_acquire);
                int64_t playPos = implPtr->queryAudibleSample(startWall, useWo);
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

                const FreqBand* bands = kFullRangeBand;
                size_t numBands = 1u;
                if (channels == 1) {
                    bands = kMonoBands;
                    numBands = 6u;
                } else if (channels == 2) {
                    bands = kStereoBands;
                    numBands = 4u;
                } else if (channels <= 4) {
                    bands = kQuadBands;
                    numBands = 2u;
                }

                float frameMaxEnergy = 0.0f;
                float instEnergy[Impl::kMaxVisChannels][6]{};
                float instFreq[Impl::kMaxVisChannels][6]{};

                for (int ch = 0; ch < channels; ch++) {
                    const std::vector<float>& srcWin = chWins[static_cast<size_t>(ch)];
                    for (size_t i = 0; i < kFftSize; i++) {
                        re[i] = srcWin[i] * hann[i];
                        im[i] = 0.0f;
                    }
                    audioFftRadix2(re, im);

                    const float invScale = 1.0f / static_cast<float>(kHalfFft);
                    for (size_t b = 0; b < numBands; b++) {
                        const size_t k0 = std::clamp<size_t>(
                                static_cast<size_t>(std::floor(bands[b].lowHz / binHz)), 1u, kHalfFft - 1u);
                        const size_t k1 = std::clamp<size_t>(
                                static_cast<size_t>(std::ceil(bands[b].highHz / binHz)), k0, kHalfFft - 1u);
                        size_t peakBin = k0;
                        float peakM = 0.0f;
                        float sumSq = 0.0f;
                        for (size_t k = k0; k <= k1; k++) {
                            const float m = std::hypot(re[k], im[k]) * invScale;
                            sumSq += m * m;
                            if (m > peakM) {
                                peakM = m;
                                peakBin = k;
                            }
                        }
                        const float rmsM = std::sqrt(sumSq / static_cast<float>(k1 - k0 + 1u));
                        const float e = std::log1p((0.65f * peakM + 0.35f * rmsM) * 58.0f);
                        instEnergy[ch][b] = e;
                        instFreq[ch][b] = std::max(30.0f, static_cast<float>(peakBin) * binHz);
                        if (e > frameMaxEnergy) frameMaxEnergy = e;
                    }
                }

                // Smooth automatic gain control so quiet & loud tracks both stay vivid without clipping.
                if (frameMaxEnergy > agcPeak) {
                    agcPeak = agcPeak * 0.72f + frameMaxEnergy * 0.28f;
                } else {
                    agcPeak = std::max(0.45f, agcPeak * 0.985f + frameMaxEnergy * 0.015f);
                }

                std::fill(coreBuf.begin(), coreBuf.end(), 0.0f);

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

                        const float freqLog = std::clamp((std::log(std::max(30.0f, st.smoothFreqHz)) - logMinHz) * invLogSpan, 0.0f, 1.0f);
                        const float visualCycles = 1.6f + 11.0f * freqLog * (0.65f + 0.35f * freqLog);
                        const float phaseSpeed = (2.6f + 6.4f * freqLog) * (0.55f + 0.85f * st.smoothAmp);
                        st.phase += dt * phaseSpeed;
                        if (st.phase > kAudioTwoPi * 64.0f) {
                            st.phase -= kAudioTwoPi * 64.0f;
                        }

                        float chOffset = 0.0f;
                        float bandOffset = 0.0f;
                        if (channels == 2) {
                            chOffset = (ch == 0 ? -1.0f : 1.0f) * static_cast<float>(dim) * 0.022f;
                            bandOffset = (static_cast<float>(b) - 0.5f * static_cast<float>(numBands - 1)) *
                                    static_cast<float>(dim) * 0.007f;
                        } else if (channels > 2) {
                            const float normIdx = (static_cast<float>(ch) / static_cast<float>(channels - 1)) * 2.0f - 1.0f;
                            chOffset = normIdx * static_cast<float>(dim) * 0.055f;
                            bandOffset = (static_cast<float>(b) - 0.5f * static_cast<float>(numBands - 1)) *
                                    static_cast<float>(dim) * 0.006f;
                        } else {
                            bandOffset = (static_cast<float>(b) - 0.5f * static_cast<float>(numBands - 1)) *
                                    static_cast<float>(dim) * 0.007f;
                        }

                        const float bandAmpScale = 1.0f - 0.20f * freqLog;
                        const float waveBaseAmp = maxVisualAmp * bandAmpScale;

                        for (size_t i = 0; i < xCount; i++) {
                            const float u = uTable[i];
                            const float taper = taperTable[i];
                            const float histSample = std::clamp(
                                    audioCatmullRom(st.history, u * static_cast<float>(kHistSlices - 1)), 0.0f, 1.0f);
                            const float amp = (0.48f * st.smoothAmp + 0.52f * histSample) * waveBaseAmp * taper;
                            const float centerY = baseCenterY + (chOffset + bandOffset) * taper;
                            ys[i] = centerY - amp * std::sin(kAudioTwoPi * visualCycles * u + st.phase);
                        }

                        Rgb col;
                        if (channels == 1) {
                            col = kMonoPalette[b % 6u];
                        } else if (channels == 2) {
                            col = (ch == 0) ? kLeftPalette[b % 4u] : kRightPalette[b % 4u];
                        } else {
                            col = kMultiChPalette[static_cast<size_t>(ch) % 16u];
                            if (numBands == 2u && b == 1u) {
                                // Slightly brighten high-band companion wave for 3-4ch files.
                                col.r = std::min(1.0f, col.r * 0.85f + 0.22f);
                                col.g = std::min(1.0f, col.g * 0.85f + 0.22f);
                                col.b = std::min(1.0f, col.b * 0.85f + 0.22f);
                            }
                        }
                        const float intensity = ((channels > 2) ? (0.28f + 0.72f * st.smoothAmp) : (0.52f + 0.48f * st.smoothAmp)) *
                                (0.72f + 0.28f * densityScale);
                        const float halfThick = (1.65f - 0.45f * freqLog) * (static_cast<float>(dim) / 512.0f) * densityScale;
                        drawAudioCurveColumnWise(
                                coreBuf, dim, dim, xStart, ys, halfThick,
                                col.r * intensity, col.g * intensity, col.b * intensity);
                    }
                }

                // Half-res optical neon glow matching the static audio thumbnail look.
                int halfW = 0, halfH = 0;
                downsample2xRgbReuse(coreBuf, dim, dim, halfCore, halfW, halfH);
                gaussianBlurRgbReuse(halfCore, halfW, halfH, std::max(1, halfW / 128), blurTmp, tightGlow);
                gaussianBlurRgbReuse(halfCore, halfW, halfH, std::max(3, halfW / 42), blurTmp, wideGlow);

                std::fill(rgba.begin(), rgba.end(), 0);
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

                        emR = emR / (1.0f + 0.72f * emR);
                        emG = emG / (1.0f + 0.72f * emG);
                        emB = emB / (1.0f + 0.72f * emB);

                        const float peak = std::clamp(std::max({emR, emG, emB}), 0.0f, 1.0f);
                        const uint8_t aByte = audioLinearToSrgbByte(peak, toSrgb);
                        if (aByte > 0) {
                            const float aLin = static_cast<float>(aByte) * (1.0f / 255.0f);
                            const float invA = 1.0f / aLin;
                            const size_t oIdx = oRow + static_cast<size_t>(x) * 4u;
                            rgba[oIdx + 0] = audioLinearToSrgbByte(emR * invA, toSrgb);
                            rgba[oIdx + 1] = audioLinearToSrgbByte(emG * invA, toSrgb);
                            rgba[oIdx + 2] = audioLinearToSrgbByte(emB * invA, toSrgb);
                            rgba[oIdx + 3] = aByte;
                        }
                    }
                }

                {
                    const std::lock_guard<std::mutex> lock(implPtr->frameMutex);
                    if (implPtr->latestFrame.size() != rgba.size()) {
                        implPtr->latestFrame.resize(rgba.size());
                    }
                    std::memcpy(implPtr->latestFrame.data(), rgba.data(), rgba.size());
                    implPtr->frameW = dim;
                    implPtr->frameH = dim;
                    implPtr->hasNewFrame = true;
                }

                nextTick += frameInterval;
                const auto now = std::chrono::steady_clock::now();
                if (now < nextTick) {
                    std::unique_lock<std::mutex> lk(implPtr->paceMutex);
                    implPtr->paceCv.wait_until(lk, nextTick, [implPtr]() {
                        return implPtr->stopRequested.load(std::memory_order_acquire);
                    });
                } else if (now > nextTick + std::chrono::milliseconds(100)) {
                    nextTick = now;
                }
            }

            implPtr->running.store(false, std::memory_order_release);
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
    return impl_ && impl_->running.load(std::memory_order_acquire);
}

bool AudioPreviewStream::takeLatestFrame(std::vector<uint8_t>& outRgba, int& outWidth, int& outHeight) {
    if (!impl_) return false;
    const std::lock_guard<std::mutex> lock(impl_->frameMutex);
    if (!impl_->hasNewFrame || impl_->latestFrame.empty() || impl_->frameW <= 0 || impl_->frameH <= 0) {
        return false;
    }
    outRgba.swap(impl_->latestFrame);
    outWidth = impl_->frameW;
    outHeight = impl_->frameH;
    impl_->hasNewFrame = false;
    return true;
}

}  // namespace media
