#include "platform/platform.hpp"
#include "platform/win32_internal.hpp"
#include "platform/win32_raii.hpp"

#include <windows.h>
#include <mmsystem.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace platform {

namespace {

struct ChimeNote {
    double startSec = 0.0;
    double freqStartHz = 587.33;
    double freqEndHz = 587.33;
    double glideSec = 0.012;
    double attackSec = 0.006;
    double decayTauSec = 0.055;
    double gain = 0.11;
};

std::vector<uint8_t> buildToastChimeWav(const std::vector<ChimeNote>& notes, const double totalSec) {
    constexpr uint32_t sampleRate = 44100u;
    constexpr uint16_t channels = 1u;
    constexpr uint16_t bitsPerSample = 16u;
    constexpr double TWO_PI = 6.28318530717958647692;
    constexpr double PI = 3.14159265358979323846;

    const uint32_t numSamples = std::max<uint32_t>(1u, static_cast<uint32_t>(std::ceil(totalSec * sampleRate)));
    const uint32_t dataBytes = numSamples * channels * (bitsPerSample / 8u);
    const uint32_t riffSize = 36u + dataBytes;

    std::vector<uint8_t> wav;
    wav.reserve(44u + dataBytes);
    auto pushU16 = [&](const uint16_t v) {
        wav.push_back(static_cast<uint8_t>(v & 0xFFu));
        wav.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    };
    auto pushU32 = [&](const uint32_t v) {
        wav.push_back(static_cast<uint8_t>(v & 0xFFu));
        wav.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
        wav.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
        wav.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    };

    // Standard 44-byte PCM WAV header.
    const char* riff = "RIFF";
    wav.insert(wav.end(), riff, riff + 4);
    pushU32(riffSize);
    const char* wavefmt = "WAVEfmt ";
    wav.insert(wav.end(), wavefmt, wavefmt + 8);
    pushU32(16u);
    pushU16(1u);  // PCM
    pushU16(channels);
    pushU32(sampleRate);
    pushU32(sampleRate * channels * (bitsPerSample / 8u));
    pushU16(static_cast<uint16_t>(channels * (bitsPerSample / 8u)));
    pushU16(bitsPerSample);
    const char* dataTag = "data";
    wav.insert(wav.end(), dataTag, dataTag + 4);
    pushU32(dataBytes);

    std::vector<double> mix(numSamples, 0.0);
    for (const ChimeNote& n : notes) {
        double phase = 0.0;
        const uint32_t startIdx = static_cast<uint32_t>(std::max(0.0, n.startSec * sampleRate));
        for (uint32_t i = startIdx; i < numSamples; i++) {
            const double t = static_cast<double>(i - startIdx) / static_cast<double>(sampleRate);
            const double glideT = (n.glideSec > 1e-6) ? std::min(1.0, t / n.glideSec) : 1.0;
            const double smoothGlide = glideT * glideT * (3.0 - 2.0 * glideT);
            const double freq = n.freqStartHz + (n.freqEndHz - n.freqStartHz) * smoothGlide;
            phase += TWO_PI * freq / static_cast<double>(sampleRate);

            const double atk = (t < n.attackSec)
                    ? (0.5 * (1.0 - std::cos(PI * t / n.attackSec)))
                    : 1.0;
            const double env1 = atk * std::exp(-t / n.decayTauSec);
            const double env2 = atk * std::exp(-t / (n.decayTauSec * 0.44));
            const double env3 = atk * std::exp(-t / (n.decayTauSec * 0.24));
            const double sample =
                    0.85 * env1 * std::sin(phase) +
                    0.12 * env2 * std::sin(2.0 * phase) +
                    0.03 * env3 * std::sin(3.0 * phase);
            mix[i] += n.gain * sample;
        }
    }

    // Gentle 16ms tail fade-out so the clip always ends smoothly at zero with no click.
    const uint32_t tailSamples = std::min<uint32_t>(numSamples, static_cast<uint32_t>(0.016 * sampleRate));
    for (uint32_t i = 0; i < numSamples; i++) {
        double v = mix[i];
        if (i + tailSamples >= numSamples && tailSamples > 0) {
            const double rem = static_cast<double>(numSamples - 1u - i) / static_cast<double>(tailSamples);
            v *= 0.5 * (1.0 - std::cos(PI * rem));
        }
        v = std::clamp(v, -0.95, 0.95);
        const auto pcm = static_cast<int16_t>(std::lround(v * 32767.0));
        pushU16(static_cast<uint16_t>(pcm));
    }
    return wav;
}

}  // namespace

void playToastSound(const ToastSoundKind kind) {
    // Pre-synthesize all 5 warm, quiet chimes once so playback is instant and zero-allocation.
    static const std::array<std::vector<uint8_t>, 5> kChimes = {
        // Info: single soft warm droplet (D5 with gentle micro-rise)
        buildToastChimeWav({
            {0.000, 540.0, 587.33, 0.014, 0.006, 0.048, 0.11},
        }, 0.175),
        // Positive: soft warm ascending major third (C5 -> E5)
        buildToastChimeWav({
            {0.000, 523.25, 523.25, 0.008, 0.006, 0.052, 0.095},
            {0.055, 659.25, 659.25, 0.008, 0.006, 0.064, 0.11},
        }, 0.245),
        // Warning: gentle soft muted two-tone step (C5 -> Bb4)
        buildToastChimeWav({
            {0.000, 523.25, 523.25, 0.008, 0.006, 0.048, 0.10},
            {0.065, 466.16, 466.16, 0.008, 0.006, 0.058, 0.10},
        }, 0.235),
        // Danger: calm muted low wooden two-tone (G4 -> E4, non-jarring)
        buildToastChimeWav({
            {0.000, 392.00, 392.00, 0.008, 0.007, 0.054, 0.11},
            {0.070, 329.63, 329.63, 0.008, 0.007, 0.066, 0.11},
        }, 0.255),
        // Custom: airy soft fifth chime (D5 -> G5)
        buildToastChimeWav({
            {0.000, 587.33, 587.33, 0.008, 0.006, 0.052, 0.095},
            {0.050, 783.99, 783.99, 0.008, 0.006, 0.065, 0.105},
        }, 0.245),
    };

    // Debounce rapid-fire toasts (e.g., scrolling zoom/thumbnail size) so audio never rattles.
    static auto lastPlay = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (lastPlay.time_since_epoch().count() != 0 &&
        std::chrono::duration_cast<std::chrono::milliseconds>(now - lastPlay).count() < 260) {
        return;
    }
    lastPlay = now;

    size_t idx = 0;
    switch (kind) {
        case ToastSoundKind::Info: idx = 0; break;
        case ToastSoundKind::Positive: idx = 1; break;
        case ToastSoundKind::Warning: idx = 2; break;
        case ToastSoundKind::Danger: idx = 3; break;
        case ToastSoundKind::Custom: idx = 4; break;
    }
    const auto& wav = kChimes[idx];
    if (!wav.empty()) {
        PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
    }
}

void drawCenteredTextOnRgba(
        uint8_t* rgba, const int imgWidth, const int imgHeight,
        const int rectLeft, const int rectTop, const int rectRight, const int rectBottom,
        const std::string& utf8Text, const int pixelHeight, const bool bold,
        const uint8_t r, const uint8_t g, const uint8_t b, const bool wordWrap) {
    if (rgba == nullptr || imgWidth <= 0 || imgHeight <= 0 || utf8Text.empty()) return;

    win32_internal::UniqueCompatibleDc memDc;
    {
        win32_internal::UniqueWindowDc screenDc = win32_internal::UniqueWindowDc::screen();
        memDc.reset(CreateCompatibleDC(screenDc.get()));
    }
    if (!memDc) return;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = imgWidth;
    bmi.bmiHeader.biHeight = -imgHeight;  // Top-down 32-bit BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    win32_internal::UniqueBitmap bmp(CreateDIBSection(memDc.get(), &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0));
    if (!bmp || dibBits == nullptr) return;

    HGDIOBJ oldBmp = SelectObject(memDc.get(), bmp.get());
    auto* bgra = static_cast<uint8_t*>(dibBits);
    const size_t pixels = static_cast<size_t>(imgWidth) * static_cast<size_t>(imgHeight);
    for (size_t i = 0; i < pixels; i++) {
        bgra[i * 4 + 0] = rgba[i * 4 + 2];
        bgra[i * 4 + 1] = rgba[i * 4 + 1];
        bgra[i * 4 + 2] = rgba[i * 4 + 0];
        bgra[i * 4 + 3] = 255;
    }

    SetBkMode(memDc.get(), TRANSPARENT);
    SetTextColor(memDc.get(), RGB(r, g, b));
    win32_internal::UniqueFont font(CreateFontW(
            -pixelHeight, 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"));
    HGDIOBJ oldFont = font ? SelectObject(memDc.get(), font.get()) : nullptr;

    const std::wstring wText = win32_internal::utf8ToWide(utf8Text);
    RECT drawRect{rectLeft, rectTop, rectRight, rectBottom};
    const UINT fmt = wordWrap
            ? (DT_CENTER | DT_WORDBREAK | DT_EDITCONTROL | DT_END_ELLIPSIS | DT_NOPREFIX)
            : (DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    DrawTextW(memDc.get(), wText.c_str(), -1, &drawRect, fmt);

    if (oldFont != nullptr) SelectObject(memDc.get(), oldFont);
    SelectObject(memDc.get(), oldBmp);

    for (size_t i = 0; i < pixels; i++) {
        rgba[i * 4 + 0] = bgra[i * 4 + 2];
        rgba[i * 4 + 1] = bgra[i * 4 + 1];
        rgba[i * 4 + 2] = bgra[i * 4 + 0];
    }
}

}  // namespace platform
