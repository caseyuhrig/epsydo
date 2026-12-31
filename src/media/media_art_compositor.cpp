#include "media/media_art_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace media_art::detail {

std::vector<uint8_t> coverCropResizeRgba(
        const uint8_t* src, const int srcW, const int srcH, const int dstW, const int dstH) {
    if (src == nullptr || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return {};
    const double srcAr = static_cast<double>(srcW) / static_cast<double>(srcH);
    const double dstAr = static_cast<double>(dstW) / static_cast<double>(dstH);

    int cropW = srcW;
    int cropH = srcH;
    if (srcAr > dstAr * 1.005) {
        cropW = std::clamp(static_cast<int>(std::lround(static_cast<double>(srcH) * dstAr)), 1, srcW);
    } else if (srcAr < dstAr * 0.995) {
        cropH = std::clamp(static_cast<int>(std::lround(static_cast<double>(srcW) / dstAr)), 1, srcH);
    }
    const int cropX = (srcW - cropW) / 2;
    const int cropY = (srcH - cropH) / 2;

    if (cropW == srcW && cropH == srcH) {
        if (srcW == dstW && srcH == dstH) {
            return std::vector<uint8_t>(src, src + static_cast<size_t>(srcW) * static_cast<size_t>(srcH) * 4u);
        }
        return resizeRgbaSrgb(src, srcW, srcH, dstW, dstH);
    }

    std::vector<uint8_t> cropped(static_cast<size_t>(cropW) * static_cast<size_t>(cropH) * 4u);
    const size_t rowBytes = static_cast<size_t>(cropW) * 4u;
    for (int y = 0; y < cropH; y++) {
        std::memcpy(
                cropped.data() + static_cast<size_t>(y) * rowBytes,
                src + (static_cast<size_t>(cropY + y) * static_cast<size_t>(srcW) + static_cast<size_t>(cropX)) * 4u,
                rowBytes);
    }
    if (cropW == dstW && cropH == dstH) return cropped;
    return resizeRgbaSrgb(cropped.data(), cropW, cropH, dstW, dstH);
}

void boxBlurSeparableRgba(std::vector<uint8_t>& rgba, const int w, const int h, const int radius) {
    if (rgba.empty() || w <= 1 || h <= 1 || radius <= 0) return;
    std::vector<uint8_t> tmp(rgba.size());
    const int diameter = radius * 2 + 1;

    for (int y = 0; y < h; y++) {
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
        int sumR = 0, sumG = 0, sumB = 0;
        for (int dx = -radius; dx <= radius; dx++) {
            const int sx = std::clamp(dx, 0, w - 1);
            const size_t o = row + static_cast<size_t>(sx) * 4u;
            sumR += rgba[o + 0];
            sumG += rgba[o + 1];
            sumB += rgba[o + 2];
        }
        for (int x = 0; x < w; x++) {
            const size_t o = row + static_cast<size_t>(x) * 4u;
            tmp[o + 0] = static_cast<uint8_t>(sumR / diameter);
            tmp[o + 1] = static_cast<uint8_t>(sumG / diameter);
            tmp[o + 2] = static_cast<uint8_t>(sumB / diameter);
            tmp[o + 3] = 255;

            const int remX = std::clamp(x - radius, 0, w - 1);
            const int addX = std::clamp(x + radius + 1, 0, w - 1);
            const size_t ro = row + static_cast<size_t>(remX) * 4u;
            const size_t ao = row + static_cast<size_t>(addX) * 4u;
            sumR += static_cast<int>(rgba[ao + 0]) - static_cast<int>(rgba[ro + 0]);
            sumG += static_cast<int>(rgba[ao + 1]) - static_cast<int>(rgba[ro + 1]);
            sumB += static_cast<int>(rgba[ao + 2]) - static_cast<int>(rgba[ro + 2]);
        }
    }

    for (int x = 0; x < w; x++) {
        int sumR = 0, sumG = 0, sumB = 0;
        for (int dy = -radius; dy <= radius; dy++) {
            const int sy = std::clamp(dy, 0, h - 1);
            const size_t o = (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            sumR += tmp[o + 0];
            sumG += tmp[o + 1];
            sumB += tmp[o + 2];
        }
        for (int y = 0; y < h; y++) {
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            rgba[o + 0] = static_cast<uint8_t>(sumR / diameter);
            rgba[o + 1] = static_cast<uint8_t>(sumG / diameter);
            rgba[o + 2] = static_cast<uint8_t>(sumB / diameter);
            rgba[o + 3] = 255;

            const int remY = std::clamp(y - radius, 0, h - 1);
            const int addY = std::clamp(y + radius + 1, 0, h - 1);
            const size_t ro = (static_cast<size_t>(remY) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            const size_t ao = (static_cast<size_t>(addY) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            sumR += static_cast<int>(tmp[ao + 0]) - static_cast<int>(tmp[ro + 0]);
            sumG += static_cast<int>(tmp[ao + 1]) - static_cast<int>(tmp[ro + 1]);
            sumB += static_cast<int>(tmp[ao + 2]) - static_cast<int>(tmp[ro + 2]);
        }
    }
}

void boxBlurAlpha(std::vector<uint8_t>& alpha, const int w, const int h, const int radius) {
    if (alpha.empty() || w <= 1 || h <= 1 || radius <= 0) return;
    std::vector<uint8_t> tmp(alpha.size());
    const int diameter = radius * 2 + 1;

    for (int y = 0; y < h; y++) {
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(w);
        int sum = 0;
        for (int dx = -radius; dx <= radius; dx++) {
            sum += alpha[row + static_cast<size_t>(std::clamp(dx, 0, w - 1))];
        }
        for (int x = 0; x < w; x++) {
            tmp[row + static_cast<size_t>(x)] = static_cast<uint8_t>(sum / diameter);
            sum += static_cast<int>(alpha[row + static_cast<size_t>(std::clamp(x + radius + 1, 0, w - 1))]) -
                   static_cast<int>(alpha[row + static_cast<size_t>(std::clamp(x - radius, 0, w - 1))]);
        }
    }
    for (int x = 0; x < w; x++) {
        int sum = 0;
        for (int dy = -radius; dy <= radius; dy++) {
            sum += tmp[static_cast<size_t>(std::clamp(dy, 0, h - 1)) * static_cast<size_t>(w) + static_cast<size_t>(x)];
        }
        for (int y = 0; y < h; y++) {
            alpha[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] =
                    static_cast<uint8_t>(sum / diameter);
            sum += static_cast<int>(tmp[static_cast<size_t>(std::clamp(y + radius + 1, 0, h - 1)) * static_cast<size_t>(w) + static_cast<size_t>(x)]) -
                   static_cast<int>(tmp[static_cast<size_t>(std::clamp(y - radius, 0, h - 1)) * static_cast<size_t>(w) + static_cast<size_t>(x)]);
        }
    }
}

platform::RgbaBitmap fitImageToMaxDim(const LoadedImage& img, const int maxDim) {
    platform::RgbaBitmap out;
    if (img.pixels == nullptr || img.width <= 0 || img.height <= 0 || maxDim <= 0) return out;
    const double scale = std::min(1.0,
            static_cast<double>(maxDim) / static_cast<double>(std::max(img.width, img.height)));
    const int dstW = std::clamp(static_cast<int>(std::lround(img.width * scale)), 1, maxDim);
    const int dstH = std::clamp(static_cast<int>(std::lround(img.height * scale)), 1, maxDim);
    if (dstW == img.width && dstH == img.height) {
        const size_t bytes = static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u;
        out.rgba.assign(img.pixels, img.pixels + bytes);
    } else {
        out.rgba = resizeRgbaSrgb(img.pixels, img.width, img.height, dstW, dstH);
    }
    out.width = dstW;
    out.height = dstH;
    out.isThumbnail = true;
    return out;
}

void computeDimsForAspect(const float targetAr, const int maxDim, int& outW, int& outH) {
    const float ar = (targetAr > 0.2f && targetAr < 5.0f) ? targetAr : (16.0f / 9.0f);
    if (ar >= 1.0f) {
        outW = maxDim;
        outH = std::clamp(static_cast<int>(std::lround(static_cast<float>(maxDim) / ar)), 32, maxDim);
    } else {
        outH = maxDim;
        outW = std::clamp(static_cast<int>(std::lround(static_cast<float>(maxDim) * ar)), 32, maxDim);
    }
}

void fitBitmapToTargetAspect(platform::RgbaBitmap& bmp, const float targetAr, const int maxDim) {
    if (bmp.rgba.empty() || bmp.width <= 0 || bmp.height <= 0 || targetAr <= 0.2f) return;
    int dstW = 0, dstH = 0;
    computeDimsForAspect(targetAr, maxDim, dstW, dstH);
    const float curAr = static_cast<float>(bmp.width) / static_cast<float>(bmp.height);
    if (std::abs(curAr - targetAr) <= 0.03f && bmp.width == dstW && bmp.height == dstH) {
        return;
    }
    std::vector<uint8_t> fitted = coverCropResizeRgba(bmp.rgba.data(), bmp.width, bmp.height, dstW, dstH);
    if (!fitted.empty()) {
        bmp.rgba = std::move(fitted);
        bmp.width = dstW;
        bmp.height = dstH;
    }
}

bool computeBottomIsLightForRgba(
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

}  // namespace media_art::detail

namespace media_art {

std::vector<uint8_t> composeLandscapeCardWithLogo(
        const uint8_t* backdropRgba, const int backdropW, const int backdropH,
        const uint8_t* logoRgba, const int logoW, const int logoH,
        const int outW, const int outH) {
    if (backdropRgba == nullptr || backdropW <= 0 || backdropH <= 0 || outW <= 0 || outH <= 0) {
        return {};
    }
    std::vector<uint8_t> canvas = detail::coverCropResizeRgba(backdropRgba, backdropW, backdropH, outW, outH);
    if (canvas.empty()) return {};

    for (int y = 0; y < outH; y++) {
        const float ny = static_cast<float>(y) / static_cast<float>(std::max(1, outH - 1));
        const float vGrad = std::clamp((ny - 0.35f) / 0.65f, 0.0f, 1.0f);
        const float vDark = vGrad * vGrad * 0.66f;
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(outW) * 4u;
        for (int x = 0; x < outW; x++) {
            const float nx = static_cast<float>(x) / static_cast<float>(std::max(1, outW - 1));
            const float leftBoost = (1.0f - std::clamp(nx / 0.75f, 0.0f, 1.0f)) * vGrad * 0.18f;
            const float darken = 1.0f - std::clamp(vDark + leftBoost, 0.0f, 0.76f);
            const size_t o = row + static_cast<size_t>(x) * 4u;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * darken));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * darken));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * darken));
            canvas[o + 3] = 255;
        }
    }

    if (logoRgba == nullptr || logoW <= 0 || logoH <= 0) {
        return canvas;
    }

    const int maxLogoW = std::max(16, (outW * 68) / 100);
    const int maxLogoH = std::max(16, (outH * 38) / 100);
    const double scale = std::min(
            static_cast<double>(maxLogoW) / static_cast<double>(logoW),
            static_cast<double>(maxLogoH) / static_cast<double>(logoH));
    const int dstLogoW = std::clamp(static_cast<int>(std::lround(logoW * scale)), 1, maxLogoW);
    const int dstLogoH = std::clamp(static_cast<int>(std::lround(logoH * scale)), 1, maxLogoH);
    const std::vector<uint8_t> resizedLogo = resizeRgbaSrgb(logoRgba, logoW, logoH, dstLogoW, dstLogoH);
    if (resizedLogo.empty()) return canvas;

    const float logoAr = static_cast<float>(dstLogoW) / static_cast<float>(std::max(1, dstLogoH));
    const int marginX = std::max(10, outW / 20);
    const int marginY = std::max(10, outH / 14);
    const int ox = (logoAr > 2.6f) ? ((outW - dstLogoW) / 2) : marginX;
    const int oy = std::max(4, outH - marginY - dstLogoH);

    const int pad = 8;
    const int shW = dstLogoW + pad * 2;
    const int shH = dstLogoH + pad * 2;
    std::vector<uint8_t> shadowAlpha(static_cast<size_t>(shW) * static_cast<size_t>(shH), 0);
    for (int y = 0; y < dstLogoH; y++) {
        for (int x = 0; x < dstLogoW; x++) {
            shadowAlpha[static_cast<size_t>(y + pad) * static_cast<size_t>(shW) + static_cast<size_t>(x + pad)] =
                    resizedLogo[(static_cast<size_t>(y) * static_cast<size_t>(dstLogoW) + static_cast<size_t>(x)) * 4u + 3u];
        }
    }
    detail::boxBlurAlpha(shadowAlpha, shW, shH, 3);
    detail::boxBlurAlpha(shadowAlpha, shW, shH, 3);

    for (int y = 0; y < shH; y++) {
        const int dy = oy - pad + y + 2;
        if (dy < 0 || dy >= outH) continue;
        for (int x = 0; x < shW; x++) {
            const int dx = ox - pad + x;
            if (dx < 0 || dx >= outW) continue;
            const float sa = (static_cast<float>(shadowAlpha[static_cast<size_t>(y) * static_cast<size_t>(shW) + static_cast<size_t>(x)]) / 255.0f) * 0.58f;
            if (sa <= 1e-4f) continue;
            const size_t o = (static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx)) * 4u;
            const float inv = 1.0f - sa;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * inv));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * inv));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * inv));
        }
    }

    for (int y = 0; y < dstLogoH; y++) {
        const int dy = oy + y;
        if (dy < 0 || dy >= outH) continue;
        for (int x = 0; x < dstLogoW; x++) {
            const int dx = ox + x;
            if (dx < 0 || dx >= outW) continue;
            const size_t so = (static_cast<size_t>(y) * static_cast<size_t>(dstLogoW) + static_cast<size_t>(x)) * 4u;
            const float sa = static_cast<float>(resizedLogo[so + 3]) / 255.0f;
            if (sa <= 1e-4f) continue;
            const size_t doff = (static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx)) * 4u;
            const float inv = 1.0f - sa;
            canvas[doff + 0] = static_cast<uint8_t>(std::clamp(std::lround(resizedLogo[so + 0] * sa + canvas[doff + 0] * inv), 0l, 255l));
            canvas[doff + 1] = static_cast<uint8_t>(std::clamp(std::lround(resizedLogo[so + 1] * sa + canvas[doff + 1] * inv), 0l, 255l));
            canvas[doff + 2] = static_cast<uint8_t>(std::clamp(std::lround(resizedLogo[so + 2] * sa + canvas[doff + 2] * inv), 0l, 255l));
            canvas[doff + 3] = 255;
        }
    }
    return canvas;
}

std::vector<uint8_t> composeLandscapeCardFromPoster(
        const uint8_t* backdropRgba, const int backdropW, const int backdropH,
        const uint8_t* posterRgba, const int posterW, const int posterH,
        const int outW, const int outH) {
    if (posterRgba == nullptr || posterW <= 0 || posterH <= 0 || outW <= 0 || outH <= 0) {
        return {};
    }

    const uint8_t* bgSrc = (backdropRgba != nullptr && backdropW > 0 && backdropH > 0) ? backdropRgba : posterRgba;
    const int bgSrcW = (backdropRgba != nullptr && backdropW > 0 && backdropH > 0) ? backdropW : posterW;
    const int bgSrcH = (backdropRgba != nullptr && backdropW > 0 && backdropH > 0) ? backdropH : posterH;

    const int blurW = std::max(32, outW / 2);
    const int blurH = std::max(18, outH / 2);
    std::vector<uint8_t> blurred = detail::coverCropResizeRgba(bgSrc, bgSrcW, bgSrcH, blurW, blurH);
    if (blurred.empty()) return {};
    detail::boxBlurSeparableRgba(blurred, blurW, blurH, 7);
    detail::boxBlurSeparableRgba(blurred, blurW, blurH, 7);
    detail::boxBlurSeparableRgba(blurred, blurW, blurH, 5);

    std::vector<uint8_t> canvas = resizeRgbaSrgb(blurred.data(), blurW, blurH, outW, outH);
    if (canvas.empty()) return {};

    for (int y = 0; y < outH; y++) {
        const float ny = (static_cast<float>(y) / static_cast<float>(std::max(1, outH - 1))) * 2.0f - 1.0f;
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(outW) * 4u;
        for (int x = 0; x < outW; x++) {
            const float nx = (static_cast<float>(x) / static_cast<float>(std::max(1, outW - 1))) * 2.0f - 1.0f;
            const float dist2 = std::min(1.5f, nx * nx * 0.65f + ny * ny * 0.65f);
            const float mul = std::clamp(0.56f - dist2 * 0.16f, 0.22f, 0.56f);
            const size_t o = row + static_cast<size_t>(x) * 4u;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * mul));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * mul));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * mul));
            canvas[o + 3] = 255;
        }
    }

    const int maxPosterH = std::max(32, (outH * 88) / 100);
    const int maxPosterW = std::max(32, (outW * 52) / 100);
    const double scale = std::min(
            static_cast<double>(maxPosterW) / static_cast<double>(posterW),
            static_cast<double>(maxPosterH) / static_cast<double>(posterH));
    const int pw = std::clamp(static_cast<int>(std::lround(posterW * scale)), 1, maxPosterW);
    const int ph = std::clamp(static_cast<int>(std::lround(posterH * scale)), 1, maxPosterH);
    const std::vector<uint8_t> fg = resizeRgbaSrgb(posterRgba, posterW, posterH, pw, ph);
    if (fg.empty()) return canvas;

    const int ox = (outW - pw) / 2;
    const int oy = (outH - ph) / 2;

    constexpr int kShadowSpread = 14;
    for (int y = std::max(0, oy - kShadowSpread); y < std::min(outH, oy + ph + kShadowSpread + 4); y++) {
        for (int x = std::max(0, ox - kShadowSpread); x < std::min(outW, ox + pw + kShadowSpread); x++) {
            const int dx = (x < ox) ? (ox - x) : ((x >= ox + pw) ? (x - (ox + pw - 1)) : 0);
            const int dy = (y < oy + 3) ? ((oy + 3) - y) : ((y >= oy + ph + 3) ? (y - (oy + ph + 2)) : 0);
            if (dx == 0 && dy == 0) continue;
            const float dist = std::hypot(static_cast<float>(dx), static_cast<float>(dy));
            if (dist >= static_cast<float>(kShadowSpread)) continue;
            const float t = 1.0f - dist / static_cast<float>(kShadowSpread);
            const float sa = t * t * 0.62f;
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(outW) + static_cast<size_t>(x)) * 4u;
            const float inv = 1.0f - sa;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * inv));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * inv));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * inv));
        }
    }

    for (int y = 0; y < ph; y++) {
        const size_t sRow = static_cast<size_t>(y) * static_cast<size_t>(pw) * 4u;
        const size_t dRow = (static_cast<size_t>(oy + y) * static_cast<size_t>(outW) + static_cast<size_t>(ox)) * 4u;
        for (int x = 0; x < pw; x++) {
            const size_t so = sRow + static_cast<size_t>(x) * 4u;
            const size_t doff = dRow + static_cast<size_t>(x) * 4u;
            const bool isBorder = (x == 0 || y == 0 || x == pw - 1 || y == ph - 1);
            if (isBorder) {
                canvas[doff + 0] = static_cast<uint8_t>(std::min(255, static_cast<int>(fg[so + 0]) * 82 / 100 + 46));
                canvas[doff + 1] = static_cast<uint8_t>(std::min(255, static_cast<int>(fg[so + 1]) * 82 / 100 + 46));
                canvas[doff + 2] = static_cast<uint8_t>(std::min(255, static_cast<int>(fg[so + 2]) * 82 / 100 + 46));
            } else {
                canvas[doff + 0] = fg[so + 0];
                canvas[doff + 1] = fg[so + 1];
                canvas[doff + 2] = fg[so + 2];
            }
            canvas[doff + 3] = 255;
        }
    }
    return canvas;
}

std::vector<uint8_t> composeSceneWithCornerPoster(
        const uint8_t* sceneRgba, const int sceneW, const int sceneH,
        const uint8_t* posterRgba, const int posterW, const int posterH,
        const int outW, const int outH) {
    if (sceneRgba == nullptr || sceneW <= 0 || sceneH <= 0 || outW <= 0 || outH <= 0) {
        return {};
    }
    std::vector<uint8_t> canvas = detail::coverCropResizeRgba(sceneRgba, sceneW, sceneH, outW, outH);
    if (canvas.empty() || posterRgba == nullptr || posterW <= 0 || posterH <= 0) {
        return canvas;
    }

    const int margin = std::clamp(outH / 22, 6, 14);
    const int dstH = std::clamp((outH * 2) / 3, 24, std::max(24, outH - margin * 2));
    const float srcAr = static_cast<float>(posterW) / static_cast<float>(posterH);
    const float clampedAr = std::clamp(srcAr, 0.50f, 0.80f);
    const int maxW = std::max(16, (outW * 42) / 100);
    const int dstW = std::clamp(static_cast<int>(std::lround(static_cast<float>(dstH) * clampedAr)), 16, maxW);

    const std::vector<uint8_t> mini = detail::coverCropResizeRgba(posterRgba, posterW, posterH, dstW, dstH);
    if (mini.empty()) return canvas;

    const int ox = margin;
    const int oy = margin;

    constexpr int kShadowSpread = 10;
    const int sy0 = std::max(0, oy - kShadowSpread);
    const int sy1 = std::min(outH, oy + dstH + kShadowSpread + 4);
    const int sx0 = std::max(0, ox - kShadowSpread);
    const int sx1 = std::min(outW, ox + dstW + kShadowSpread + 3);
    for (int y = sy0; y < sy1; y++) {
        for (int x = sx0; x < sx1; x++) {
            const int sx = x - 2;
            const int sy = y - 3;
            const int dx = (sx < ox) ? (ox - sx) : ((sx >= ox + dstW) ? (sx - (ox + dstW - 1)) : 0);
            const int dy = (sy < oy) ? (oy - sy) : ((sy >= oy + dstH) ? (sy - (oy + dstH - 1)) : 0);
            if (dx == 0 && dy == 0) continue;
            const float dist = std::hypot(static_cast<float>(dx), static_cast<float>(dy));
            if (dist >= static_cast<float>(kShadowSpread)) continue;
            const float t = 1.0f - (dist / static_cast<float>(kShadowSpread));
            const float sa = t * t * 0.64f;
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(outW) + static_cast<size_t>(x)) * 4u;
            const float inv = 1.0f - sa;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * inv));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * inv));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * inv));
        }
    }

    for (int y = 0; y < dstH; y++) {
        const int dy = oy + y;
        if (dy < 0 || dy >= outH) continue;
        const size_t sRow = static_cast<size_t>(y) * static_cast<size_t>(dstW) * 4u;
        const size_t dRow = static_cast<size_t>(dy) * static_cast<size_t>(outW) * 4u;
        for (int x = 0; x < dstW; x++) {
            const int dx = ox + x;
            if (dx < 0 || dx >= outW) continue;
            const size_t so = sRow + static_cast<size_t>(x) * 4u;
            const size_t doff = dRow + static_cast<size_t>(dx) * 4u;
            canvas[doff + 0] = mini[so + 0];
            canvas[doff + 1] = mini[so + 1];
            canvas[doff + 2] = mini[so + 2];
            canvas[doff + 3] = 255;
        }
    }
    return canvas;
}

}  // namespace media_art
