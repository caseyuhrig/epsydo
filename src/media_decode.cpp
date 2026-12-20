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

        const int inRate = (codec.ctx->sample_rate > 0) ? codec.ctx->sample_rate : sr;
        const int inCh = std::max(1, codec.ctx->ch_layout.nb_channels);
        const int outCh = (inCh == 1) ? 1 : 2;

        AVChannelLayout inLayout{};
        if (av_channel_layout_check(&codec.ctx->ch_layout) && codec.ctx->ch_layout.nb_channels > 0) {
            av_channel_layout_copy(&inLayout, &codec.ctx->ch_layout);
        } else {
            av_channel_layout_default(&inLayout, inCh);
        }
        AVChannelLayout outLayout{};
        av_channel_layout_default(&outLayout, outCh);

        SwrGuard swr;
        const int swrAllocRes = swr_alloc_set_opts2(
                &swr.ctx,
                &outLayout, AV_SAMPLE_FMT_FLT, sr,
                &inLayout, codec.ctx->sample_fmt, inRate,
                0, nullptr);
        av_channel_layout_uninit(&inLayout);
        av_channel_layout_uninit(&outLayout);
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
            const size_t needFloats = static_cast<size_t>(maxOut) * static_cast<size_t>(outCh);
            if (tmpBuf.size() < needFloats) {
                tmpBuf.resize(needFloats);
            }
            uint8_t* outPlanes[1] = { reinterpret_cast<uint8_t*>(tmpBuf.data()) };
            const int got = swr_convert(swr.ctx, outPlanes, maxOut, inData, inNbSamples);
            if (got <= 0) return;
            const size_t take = std::min<size_t>(static_cast<size_t>(got), maxFrames - collectedFrames);
            samples.insert(samples.end(), tmpBuf.data(), tmpBuf.data() + take * static_cast<size_t>(outCh));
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

        // Collapse dual-mono stereo tracks down to mono so the waveform renders a single clean curve.
        int finalCh = outCh;
        if (outCh == 2) {
            bool isMono = true;
            const size_t step = std::max<size_t>(1u, collectedFrames / 2048u);
            for (size_t i = 0; i < collectedFrames; i += step) {
                if (std::abs(samples[i * 2u] - samples[i * 2u + 1u]) > 1e-4f) {
                    isMono = false;
                    break;
                }
            }
            if (isMono) {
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

}  // namespace media
