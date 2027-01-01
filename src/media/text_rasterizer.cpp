#include "media/text_rasterizer.hpp"

#include "platform/platform.hpp"

#include <cobbletext/cobbletext.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace media {
namespace {

bool readFontBytes(const std::filesystem::path& path, std::vector<uint8_t>& out) {
    out.clear();
    if (path.empty()) return false;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streamsize sz = in.tellg();
    if (sz <= 0 || sz > 64 * 1024 * 1024) return false;
    in.seekg(0, std::ios::beg);
    out.resize(static_cast<size_t>(sz));
    return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}

size_t prevUtf8Boundary(const std::string& s, size_t pos) {
    if (pos == 0) return 0;
    pos = std::min(pos, s.size());
    pos--;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0u) == 0x80u) {
        pos--;
    }
    return pos;
}

class CobbletextRasterizer {
public:
    static CobbletextRasterizer& instance() {
        static CobbletextRasterizer inst;
        return inst;
    }

    void drawCentered(
            uint8_t* rgba, const int imgWidth, const int imgHeight,
            const int rectLeft, const int rectTop, const int rectRight, const int rectBottom,
            const std::string& utf8Text, const int pixelHeight, const bool bold,
            const uint8_t r, const uint8_t g, const uint8_t b, const bool wordWrap) {
        if (rgba == nullptr || imgWidth <= 0 || imgHeight <= 0 || utf8Text.empty()) return;
        const int clipL = std::max(0, rectLeft);
        const int clipT = std::max(0, rectTop);
        const int clipR = std::min(imgWidth, rectRight);
        const int clipB = std::min(imgHeight, rectBottom);
        const int rectW = clipR - clipL;
        const int rectH = clipB - clipT;
        if (rectW <= 0 || rectH <= 0) return;

        const std::lock_guard<std::mutex> lock(mutex_);
        ensureInitialized();
        if (!library_ || !engine_ || primaryFont_ == 0) return;

        const cobbletext::FontID fontId = (bold && boldFont_ != 0) ? boldFont_ : primaryFont_;
        const double fontSize = std::max(6.0, static_cast<double>(pixelHeight));

        auto shapeText = [&](const std::string& text, const uint32_t maxLineW) {
            engine_->clear();
            engine_->font = fontId;
            engine_->fontSize = fontSize;
            engine_->lineLength = maxLineW;
            engine_->textAlignment = cobbletext::TextAlignment::Center;
            engine_->addTextUTF8(text);
            engine_->layOut();
        };

        std::string displayText = utf8Text;
        if (wordWrap) {
            shapeText(displayText, static_cast<uint32_t>(rectW));
        } else {
            shapeText(displayText, 0u);
            if (static_cast<double>(engine_->outputInfo.textWidth) > static_cast<double>(rectW)) {
                size_t lo = 0;
                size_t hi = displayText.size();
                std::string best = "...";
                while (lo < hi) {
                    const size_t mid = prevUtf8Boundary(displayText, lo + (hi - lo + 1) / 2);
                    const std::string cand = displayText.substr(0, mid) + "...";
                    shapeText(cand, 0u);
                    if (static_cast<double>(engine_->outputInfo.textWidth) <= static_cast<double>(rectW)) {
                        best = cand;
                        lo = mid;
                        if (mid == hi) break;
                    } else {
                        if (mid == 0 || mid == lo) break;
                        hi = prevUtf8Boundary(displayText, mid);
                    }
                }
                displayText = std::move(best);
                shapeText(displayText, 0u);
            }
        }

        engine_->rasterize();
        const std::vector<cobbletext::AdvanceInfo> advances = engine_->advances();

        struct PlacedGlyph {
            cobbletext::GlyphID glyphId = 0;
            float x = 0.0f;
            float y = 0.0f;
        };
        std::vector<PlacedGlyph> placed;
        placed.reserve(advances.size());

        float penX = 0.0f;
        float penY = 0.0f;
        bool haveInk = false;
        float minX = 0.0f, minY = 0.0f, maxX = 0.0f, maxY = 0.0f;

        for (const cobbletext::AdvanceInfo& adv : advances) {
            if (adv.type == cobbletext::AdvanceType::Glyph) {
                const float gx = penX + static_cast<float>(adv.glyphOffsetX);
                const float gy = penY + static_cast<float>(adv.glyphOffsetY);
                placed.push_back({adv.glyphID, gx, gy});
                const cobbletext::GlyphInfo gi = library_->getGlyphInfo(adv.glyphID);
                if (gi.imageWidth > 0 && gi.imageHeight > 0) {
                    const float x0 = gx + static_cast<float>(gi.imageOffsetX);
                    const float y0 = gy + static_cast<float>(gi.imageOffsetY);
                    const float x1 = x0 + static_cast<float>(gi.imageWidth);
                    const float y1 = y0 + static_cast<float>(gi.imageHeight);
                    if (!haveInk) {
                        minX = x0; minY = y0; maxX = x1; maxY = y1;
                        haveInk = true;
                    } else {
                        minX = std::min(minX, x0);
                        minY = std::min(minY, y0);
                        maxX = std::max(maxX, x1);
                        maxY = std::max(maxY, y1);
                    }
                }
            }
            penX += static_cast<float>(adv.advanceX);
            penY += static_cast<float>(adv.advanceY);
        }
        if (!haveInk) return;

        // Center horizontally in rect; for single-line or short wrapped blocks center vertically too.
        const float inkW = maxX - minX;
        const float inkH = maxY - minY;
        const float originX = static_cast<float>(clipL) + (static_cast<float>(rectW) - inkW) * 0.5f - minX;
        const float originY = (inkH <= static_cast<float>(rectH))
                ? (static_cast<float>(clipT) + (static_cast<float>(rectH) - inkH) * 0.5f - minY)
                : (static_cast<float>(clipT) - minY);

        for (const PlacedGlyph& pg : placed) {
            const cobbletext::GlyphInfo gi = library_->getGlyphInfo(pg.glyphId);
            if (gi.imageWidth == 0 || gi.imageHeight == 0) continue;
            if (gi.image.size() < static_cast<size_t>(gi.imageWidth) * static_cast<size_t>(gi.imageHeight)) continue;

            const int dstX0 = static_cast<int>(std::lround(originX + pg.x)) + gi.imageOffsetX;
            const int dstY0 = static_cast<int>(std::lround(originY + pg.y)) + gi.imageOffsetY;
            for (uint32_t sy = 0; sy < gi.imageHeight; sy++) {
                const int dy = dstY0 + static_cast<int>(sy);
                if (dy < clipT || dy >= clipB) continue;
                const size_t srcRow = static_cast<size_t>(sy) * gi.imageWidth;
                for (uint32_t sx = 0; sx < gi.imageWidth; sx++) {
                    const int dx = dstX0 + static_cast<int>(sx);
                    if (dx < clipL || dx >= clipR) continue;
                    const uint32_t cov = gi.image[srcRow + sx];
                    if (cov == 0u) continue;
                    const size_t outOff = (static_cast<size_t>(dy) * static_cast<size_t>(imgWidth) +
                                           static_cast<size_t>(dx)) * 4u;
                    const uint32_t inv = 255u - cov;
                    rgba[outOff + 0] = static_cast<uint8_t>((static_cast<uint32_t>(r) * cov + rgba[outOff + 0] * inv + 127u) / 255u);
                    rgba[outOff + 1] = static_cast<uint8_t>((static_cast<uint32_t>(g) * cov + rgba[outOff + 1] * inv + 127u) / 255u);
                    rgba[outOff + 2] = static_cast<uint8_t>((static_cast<uint32_t>(b) * cov + rgba[outOff + 2] * inv + 127u) / 255u);
                }
            }
        }
    }

private:
    void ensureInitialized() {
        if (initialized_) return;
        initialized_ = true;
        library_ = std::make_shared<cobbletext::Library>();
        engine_ = std::make_unique<cobbletext::Engine>(library_);

        auto loadOne = [&](const std::filesystem::path& p) -> cobbletext::FontID {
            std::vector<uint8_t> bytes;
            if (!readFontBytes(p, bytes)) return 0;
            return library_->loadFontBytes(bytes.data(), bytes.size(), 0);
        };

        primaryFont_ = loadOne(platform::defaultUiFontPath());
        boldFont_ = loadOne(platform::defaultUiBoldFontPath());
        if (boldFont_ != 0 && primaryFont_ != 0) {
            library_->setFontAlternative(boldFont_, primaryFont_);
        }
        cobbletext::FontID prev = primaryFont_;
        for (const std::filesystem::path& fb : platform::defaultUiFallbackFontPaths()) {
            const cobbletext::FontID id = loadOne(fb);
            if (id != 0 && prev != 0) {
                library_->setFontAlternative(prev, id);
                prev = id;
            }
        }
    }

    std::mutex mutex_;
    bool initialized_ = false;
    std::shared_ptr<cobbletext::Library> library_;
    std::unique_ptr<cobbletext::Engine> engine_;
    cobbletext::FontID primaryFont_ = 0;
    cobbletext::FontID boldFont_ = 0;
};

}  // namespace

void drawCenteredTextOnRgba(
        uint8_t* rgba, const int imgWidth, const int imgHeight,
        const int rectLeft, const int rectTop, const int rectRight, const int rectBottom,
        const std::string& utf8Text, const int pixelHeight, const bool bold,
        const uint8_t r, const uint8_t g, const uint8_t b, const bool wordWrap) {
    CobbletextRasterizer::instance().drawCentered(
            rgba, imgWidth, imgHeight,
            rectLeft, rectTop, rectRight, rectBottom,
            utf8Text, pixelHeight, bold, r, g, b, wordWrap);
}

}  // namespace media
