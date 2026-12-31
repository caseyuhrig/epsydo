#include "ui/ui_font.hpp"

#include <cobbletext/cobbletext.hpp>
#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <functional>
#include <unordered_map>
#include <vector>

struct UiFontAtlas::Impl {
    struct AtlasEntry {
        uint32_t x = 0;
        uint32_t y = 0;
        uint32_t w = 0;
        uint32_t h = 0;
        int32_t offsetX = 0;
        int32_t offsetY = 0;
    };

    struct ShapedGlyph {
        cobbletext::GlyphID glyphId = 0;
        float relX = 0.0f;
        float relY = 0.0f;
    };

    struct PrefixBreak {
        size_t utf8Bytes = 0;
        float widthPx = 0.0f;
    };

    struct ShapedRun {
        float width = 0.0f;
        float inkRight = 0.0f;
        float height = 0.0f;
        std::string cleaned;
        std::vector<ShapedGlyph> glyphs;
        std::vector<PrefixBreak> prefixBreaks;
        bool monotonicLtr = true;
    };

    struct FontMetrics {
        float capTop = 3.0f;      // Top of uppercase ink ("H") relative to Cobbletext run origin
        float baseline = 13.0f;   // Bottom of uppercase ink ("H") relative to Cobbletext run origin
        float capHeight = 10.0f;  // baseline - capTop
        float descender = 3.0f;   // Tail distance below baseline (bottom of "gpyq" - baseline)
        float lineHeight = 18.0f; // Full typographic line step
    };

    bool valid = false;
    float dpiScale = 1.0f;
    uint32_t atlasSize = 512;
    uint64_t atlasGeneration = 0;
    std::vector<uint8_t> atlasPixels;

    std::shared_ptr<cobbletext::Library> library;
    std::unique_ptr<cobbletext::Engine> engine;
    cobbletext::FontID primaryFont = 0;
    cobbletext::FontID boldFont = 0;
    cobbletext::FontID iconFont = 0;

    struct FontChainEntry {
        cobbletext::FontID fontId = 0;
        FT_Face ftFace = nullptr;
        std::vector<uint8_t> bytes;
    };
    FT_Library ftLib = nullptr;
    std::vector<FontChainEntry> fontChain;
    std::vector<std::filesystem::path> pendingFallbackPaths;
    bool fallbackFontsLoaded = false;
    std::filesystem::path pendingBoldFontPath;
    bool boldFontAttempted = false;
    FT_Face boldFtFace = nullptr;
    std::vector<uint8_t> boldFontBytes;
    std::unordered_map<uint32_t, cobbletext::FontID> codepointFontCache;

    ~Impl() {
        releaseFreeTypeFaces();
        if (ftLib != nullptr) {
            FT_Done_FreeType(ftLib);
            ftLib = nullptr;
        }
    }

    void releaseFreeTypeFaces() {
        for (FontChainEntry& entry : fontChain) {
            if (entry.ftFace != nullptr) {
                FT_Done_Face(entry.ftFace);
                entry.ftFace = nullptr;
            }
        }
        fontChain.clear();
        if (boldFtFace != nullptr) {
            FT_Done_Face(boldFtFace);
            boldFtFace = nullptr;
        }
        boldFontBytes.clear();
        codepointFontCache.clear();
    }

    float pixelSizes[static_cast<int>(UiFontSize::Count)] = {12.0f, 13.5f, 15.5f, 13.5f, 16.0f};
    FontMetrics metrics[static_cast<int>(UiFontSize::Count)];

    float visualSingleLineHeight(const FontMetrics& fm) const {
        return std::ceil(fm.capHeight + fm.descender * UI_TEXT_DESCENDER_WEIGHT);
    }

    void measureInkVerticalSpan(
            const ShapedRun& run,
            bool& outFound,
            float& outMinY,
            float& outMaxY) const {
        outFound = false;
        outMinY = 0.0f;
        outMaxY = 0.0f;
        for (const ShapedGlyph& sg : run.glyphs) {
            const auto it = atlasTable.find(sg.glyphId);
            if (it == atlasTable.end()) continue;
            const AtlasEntry& e = it->second;
            if (e.w == 0 || e.h == 0) continue;
            const float y0 = sg.relY + static_cast<float>(e.offsetY);
            const float y1 = y0 + static_cast<float>(e.h);
            if (!outFound) {
                outMinY = y0;
                outMaxY = y1;
                outFound = true;
            } else {
                outMinY = std::min(outMinY, y0);
                outMaxY = std::max(outMaxY, y1);
            }
        }
    }

    void measureFontMetricsForSize(const UiFontSize size) {
        const int idx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
        FontMetrics fm;
        fm.lineHeight = std::round(pixelSizes[idx] * 1.35f);
        fm.capHeight = std::round(pixelSizes[idx] * 0.72f);
        fm.descender = std::round(pixelSizes[idx] * 0.24f);
        fm.capTop = std::max(0.0f, std::round((fm.lineHeight - fm.capHeight - fm.descender) * 0.5f));
        fm.baseline = fm.capTop + fm.capHeight;

        const ShapedRun& agRun = getCachedSingleLine("Ag", size);
        if (agRun.height > 4.0f) {
            fm.lineHeight = agRun.height;
        }
        const ShapedRun& capRun = getCachedSingleLine("H", size);
        const ShapedRun& descRun = getCachedSingleLine("gpyq", size);
        bool hasCap = false, hasDesc = false;
        float capMinY = 0.0f, capMaxY = 0.0f;
        float descMinY = 0.0f, descMaxY = 0.0f;
        measureInkVerticalSpan(capRun, hasCap, capMinY, capMaxY);
        measureInkVerticalSpan(descRun, hasDesc, descMinY, descMaxY);
        if (hasCap && capMaxY > capMinY + 2.0f) {
            fm.capTop = capMinY;
            fm.baseline = capMaxY;
            fm.capHeight = capMaxY - capMinY;
            if (hasDesc && descMaxY > capMaxY) {
                fm.descender = descMaxY - capMaxY;
            } else {
                fm.descender = std::max(0.0f, fm.lineHeight - capMaxY);
            }
        }
        metrics[idx] = fm;
    }

    struct ParagraphCacheKey {
        int sizeIdx = 0;
        uint32_t lineLenPx = 0;
        std::string utf8;

        bool operator==(const ParagraphCacheKey& other) const {
            return sizeIdx == other.sizeIdx &&
                   lineLenPx == other.lineLenPx &&
                   utf8 == other.utf8;
        }
    };

    struct ParagraphCacheKeyHash {
        size_t operator()(const ParagraphCacheKey& k) const noexcept {
            size_t h = std::hash<std::string>{}(k.utf8);
            h ^= std::hash<uint32_t>{}(k.lineLenPx) + 0x9e3779b9u + (h << 6) + (h >> 2);
            h ^= std::hash<int>{}(k.sizeIdx) + 0x9e3779b9u + (h << 6) + (h >> 2);
            return h;
        }
    };

    std::unordered_map<cobbletext::GlyphID, AtlasEntry> atlasTable;
    std::unordered_map<std::string, ShapedRun> lineCache[static_cast<int>(UiFontSize::Count)];
    std::unordered_map<ParagraphCacheKey, ShapedRun, ParagraphCacheKeyHash> paragraphCache;
    std::unordered_map<uint64_t, ShapedRun> iconCache;

    static std::string encodeUtf8Codepoint(const uint32_t cp) {
        std::string out;
        if (cp < 0x80u) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800u) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000u) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
        return out;
    }

    bool readFontFileBytes(const std::filesystem::path& fontPath, std::vector<uint8_t>& outBytes) const {
        outBytes.clear();
        if (fontPath.empty()) return false;
        std::ifstream in(fontPath, std::ios::binary | std::ios::ate);
        if (!in) return false;
        const std::streamsize sz = in.tellg();
        if (sz <= 0 || sz > 64 * 1024 * 1024) return false;
        in.seekg(0, std::ios::beg);
        outBytes.resize(static_cast<size_t>(sz));
        return static_cast<bool>(in.read(reinterpret_cast<char*>(outBytes.data()), sz));
    }

    cobbletext::FontID loadFontFromPath(const std::filesystem::path& fontPath) {
        if (!library) return 0;
        std::vector<uint8_t> bytes;
        if (!readFontFileBytes(fontPath, bytes)) return 0;
        return library->loadFontBytes(bytes.data(), bytes.size(), 0);
    }

    cobbletext::FontID loadChainFontFromPath(const std::filesystem::path& fontPath) {
        if (!library) return 0;
        std::vector<uint8_t> bytes;
        if (!readFontFileBytes(fontPath, bytes)) return 0;
        const cobbletext::FontID id = library->loadFontBytes(bytes.data(), bytes.size(), 0);
        if (id == 0) return 0;

        FontChainEntry entry;
        entry.fontId = id;
        entry.bytes = std::move(bytes);
        if (ftLib != nullptr) {
            FT_Face face = nullptr;
            if (FT_New_Memory_Face(
                        ftLib,
                        entry.bytes.data(),
                        static_cast<FT_Long>(entry.bytes.size()),
                        0,
                        &face) == 0 && face != nullptr) {
                FT_Select_Charmap(face, FT_ENCODING_UNICODE);
                entry.ftFace = face;
            }
        }
        fontChain.push_back(std::move(entry));
        return id;
    }

    void ensureFallbackFontsLoaded() {
        if (fallbackFontsLoaded || !library || primaryFont == 0) return;
        fallbackFontsLoaded = true;
        cobbletext::FontID prevFont = primaryFont;
        for (const std::filesystem::path& fbPath : pendingFallbackPaths) {
            const cobbletext::FontID fbId = loadChainFontFromPath(fbPath);
            if (fbId != 0) {
                library->setFontAlternative(prevFont, fbId);
                prevFont = fbId;
            }
        }
        pendingFallbackPaths.clear();
    }

    void ensureBoldFontLoaded() {
        if (boldFontAttempted || !library) return;
        boldFontAttempted = true;
        if (pendingBoldFontPath.empty()) return;
        std::vector<uint8_t> bytes;
        if (readFontFileBytes(pendingBoldFontPath, bytes)) {
            const cobbletext::FontID bid = library->loadFontBytes(bytes.data(), bytes.size(), 0);
            if (bid != 0) {
                boldFont = bid;
                boldFontBytes = std::move(bytes);
                if (ftLib != nullptr) {
                    FT_Face face = nullptr;
                    if (FT_New_Memory_Face(
                                ftLib,
                                boldFontBytes.data(),
                                static_cast<FT_Long>(boldFontBytes.size()),
                                0,
                                &face) == 0 && face != nullptr) {
                        FT_Select_Charmap(face, FT_ENCODING_UNICODE);
                        boldFtFace = face;
                    }
                }
                if (primaryFont != 0) {
                    library->setFontAlternative(boldFont, primaryFont);
                }
                if (valid) {
                    measureFontMetricsForSize(UiFontSize::RegularBold);
                    measureFontMetricsForSize(UiFontSize::MediumBold);
                }
            }
        }
        pendingBoldFontPath.clear();
    }

    cobbletext::FontID resolveFontForCodepoint(const uint32_t cp) {
        if (cp < 0x80u) {
            return primaryFont;
        }
        ensureFallbackFontsLoaded();
        if (fontChain.size() <= 1u) {
            return primaryFont;
        }
        if (const auto it = codepointFontCache.find(cp); it != codepointFontCache.end()) {
            return it->second;
        }
        cobbletext::FontID chosen = primaryFont;
        for (const FontChainEntry& entry : fontChain) {
            if (entry.ftFace != nullptr && FT_Get_Char_Index(entry.ftFace, static_cast<FT_ULong>(cp)) != 0) {
                chosen = entry.fontId;
                break;
            }
        }
        if (codepointFontCache.size() > 8192u) {
            codepointFontCache.clear();
        }
        codepointFontCache.emplace(cp, chosen);
        return chosen;
    }

    static bool decodeUtf8Next(const std::string& s, size_t& i, uint32_t& outCp) {
        if (i >= s.size()) return false;
        const unsigned char c0 = static_cast<unsigned char>(s[i]);
        if (c0 < 0x80u) {
            outCp = c0;
            i += 1;
            return true;
        }
        if ((c0 & 0xE0u) == 0xC0u && i + 1 < s.size()) {
            outCp = ((c0 & 0x1Fu) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3Fu);
            i += 2;
            return true;
        }
        if ((c0 & 0xF0u) == 0xE0u && i + 2 < s.size()) {
            outCp = ((c0 & 0x0Fu) << 12) |
                    ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 6) |
                    (static_cast<unsigned char>(s[i + 2]) & 0x3Fu);
            i += 3;
            return true;
        }
        if ((c0 & 0xF8u) == 0xF0u && i + 3 < s.size()) {
            outCp = ((c0 & 0x07u) << 18) |
                    ((static_cast<unsigned char>(s[i + 1]) & 0x3Fu) << 12) |
                    ((static_cast<unsigned char>(s[i + 2]) & 0x3Fu) << 6) |
                    (static_cast<unsigned char>(s[i + 3]) & 0x3Fu);
            i += 4;
            return true;
        }
        outCp = 0xFFFDu;
        i += 1;
        return true;
    }

    void syncAtlasIfNeeded() {
        if (!engine || engine->tilesValid()) return;

        engine->rasterize();

        constexpr uint32_t kMaxAtlasSize = 4096u;
        uint32_t size = std::clamp(atlasSize, 512u, kMaxAtlasSize);
        while (true) {
            if (!engine->packTiles(size, size) || size >= kMaxAtlasSize) {
                break;
            }
            size = std::min(size * 2u, kMaxAtlasSize);
        }
        atlasSize = size;
        atlasPixels.assign(static_cast<size_t>(atlasSize) * static_cast<size_t>(atlasSize), 0);
        atlasTable.clear();

        const std::vector<cobbletext::TileInfo> tiles = engine->tiles();
        for (const cobbletext::TileInfo& tile : tiles) {
            const cobbletext::GlyphInfo glyph = library->getGlyphInfo(tile.glyphID);
            AtlasEntry entry;
            entry.x = tile.atlasX;
            entry.y = tile.atlasY;
            entry.w = glyph.imageWidth;
            entry.h = glyph.imageHeight;
            entry.offsetX = glyph.imageOffsetX;
            entry.offsetY = glyph.imageOffsetY;
            atlasTable.emplace(tile.glyphID, entry);

            if (glyph.imageWidth > 0 && glyph.imageHeight > 0 &&
                glyph.image.size() >= static_cast<size_t>(glyph.imageWidth) * static_cast<size_t>(glyph.imageHeight)) {
                for (uint32_t gy = 0; gy < glyph.imageHeight; gy++) {
                    const uint32_t ay = tile.atlasY + gy;
                    if (ay >= atlasSize) break;
                    const size_t srcOff = static_cast<size_t>(gy) * glyph.imageWidth;
                    const size_t dstOff = static_cast<size_t>(ay) * atlasSize + tile.atlasX;
                    const uint32_t copyW = std::min(glyph.imageWidth, atlasSize - tile.atlasX);
                    std::copy_n(glyph.image.data() + srcOff, copyW, atlasPixels.data() + dstOff);
                }
            }
        }
        atlasGeneration++;
    }

    static std::string stripInvisibleFormatChars(const std::string& utf8) {
        std::string out;
        out.reserve(utf8.size());
        size_t i = 0;
        while (i < utf8.size()) {
            const unsigned char c0 = static_cast<unsigned char>(utf8[i]);
            if (c0 < 0x80u) {
                out.push_back(utf8[i++]);
                continue;
            }
            if ((c0 & 0xF0u) == 0xE0u && i + 2 < utf8.size()) {
                const unsigned char c1 = static_cast<unsigned char>(utf8[i + 1]);
                const unsigned char c2 = static_cast<unsigned char>(utf8[i + 2]);
                const uint32_t cp = ((c0 & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
                // Strip invisible Unicode bidi/format markers (e.g. U+200E LRM emitted by Windows Shell
                // around drive letters like "(C:\u200E)"), which otherwise render as .notdef boxes.
                const bool invisible =
                        (cp >= 0x200Bu && cp <= 0x200Fu) ||
                        (cp >= 0x202Au && cp <= 0x202Eu) ||
                        (cp >= 0x2060u && cp <= 0x206Fu) ||
                        cp == 0xFEFFu;
                if (invisible) {
                    i += 3;
                    continue;
                }
                out.append(utf8, i, 3);
                i += 3;
                continue;
            }
            out.push_back(utf8[i++]);
        }
        return out;
    }

    ShapedRun shapeWithFont(
            const std::string& utf8,
            const cobbletext::FontID fontId,
            const double fontSizePx,
            const uint32_t lineLength) {
        ShapedRun run;
        if (!valid || !engine || utf8.empty() || fontId == 0) return run;

        const std::string cleaned = stripInvisibleFormatChars(utf8);
        if (cleaned.empty()) return run;

        engine->clear();
        engine->font = fontId;
        engine->fontSize = fontSizePx;
        engine->lineLength = lineLength;
        engine->textAlignment = cobbletext::TextAlignment::Start;

        bool hasNonAscii = false;
        const bool isPrimaryOrBold = (fontId == primaryFont || (boldFont != 0 && fontId == boldFont));
        if (isPrimaryOrBold && (fontChain.size() > 1u || !fallbackFontsLoaded)) {
            for (unsigned char ch : cleaned) {
                if (ch >= 0x80u) {
                    hasNonAscii = true;
                    break;
                }
            }
        }
        if (hasNonAscii) {
            ensureFallbackFontsLoaded();
        }
        if (hasNonAscii && fontChain.size() > 1u) {
            // Split into per-font spans using exact FreeType cmap coverage so mixed symbol/fullwidth/CJK
            // runs (e.g. " ⚡ ｜ ") each render from the first fallback font that supports that codepoint.
            size_t spanStart = 0;
            cobbletext::FontID spanFont = fontId;
            bool haveSpan = false;
            size_t i = 0;
            while (i < cleaned.size()) {
                const size_t charStart = i;
                uint32_t cp = 0;
                decodeUtf8Next(cleaned, i, cp);
                cobbletext::FontID f = fontId;
                if (cp >= 0x80u) {
                    if (fontId == boldFont && boldFtFace != nullptr &&
                        FT_Get_Char_Index(boldFtFace, static_cast<FT_ULong>(cp)) != 0) {
                        f = boldFont;
                    } else {
                        f = resolveFontForCodepoint(cp);
                    }
                }
                if (!haveSpan) {
                    spanStart = charStart;
                    spanFont = f;
                    haveSpan = true;
                } else if (f != spanFont) {
                    engine->font = spanFont;
                    engine->addTextUTF8(cleaned.data() + spanStart, static_cast<int32_t>(charStart - spanStart));
                    spanStart = charStart;
                    spanFont = f;
                }
            }
            if (haveSpan && spanStart < cleaned.size()) {
                engine->font = spanFont;
                engine->addTextUTF8(cleaned.data() + spanStart, static_cast<int32_t>(cleaned.size() - spanStart));
            }
        } else {
            engine->addTextUTF8(cleaned);
        }
        engine->layOut();
        syncAtlasIfNeeded();

        run.width = static_cast<float>(engine->outputInfo.textWidth);
        run.height = static_cast<float>(engine->outputInfo.textHeight);
        run.cleaned = cleaned;

        // Build UTF-16 code unit index -> UTF-8 byte offset map so Cobbletext's AdvanceInfo::textIndex
        // maps directly back to exact UTF-8 byte boundaries for O(1)-shaping truncation.
        std::vector<size_t> utf16ToUtf8;
        utf16ToUtf8.reserve(cleaned.size() + 1);
        for (size_t i = 0; i < cleaned.size();) {
            const unsigned char c = static_cast<unsigned char>(cleaned[i]);
            size_t len = 1;
            if ((c & 0xE0u) == 0xC0u) len = 2;
            else if ((c & 0xF0u) == 0xE0u) len = 3;
            else if ((c & 0xF8u) == 0xF0u) len = 4;
            len = std::min(len, cleaned.size() - i);
            utf16ToUtf8.push_back(i);
            if (len == 4) {
                utf16ToUtf8.push_back(i);  // Surrogate pair occupies 2 UTF-16 code units.
            }
            i += len;
        }
        utf16ToUtf8.push_back(cleaned.size());

        const std::vector<cobbletext::AdvanceInfo> advances = engine->advances();
        run.glyphs.reserve(advances.size());
        run.prefixBreaks.reserve(cleaned.size() + 1);
        float penX = 0.0f;
        float penY = 0.0f;
        bool seenGlyph = false;
        size_t lastUtf8Start = 0;
        for (const cobbletext::AdvanceInfo& adv : advances) {
            if (adv.type == cobbletext::AdvanceType::Glyph) {
                const size_t utf8Start = (adv.textIndex < utf16ToUtf8.size())
                        ? utf16ToUtf8[adv.textIndex]
                        : cleaned.size();
                if (!seenGlyph) {
                    run.prefixBreaks.push_back({utf8Start, penX});
                    lastUtf8Start = utf8Start;
                    seenGlyph = true;
                } else if (utf8Start > lastUtf8Start) {
                    run.prefixBreaks.push_back({utf8Start, penX});
                    lastUtf8Start = utf8Start;
                } else if (utf8Start < lastUtf8Start) {
                    run.monotonicLtr = false;
                }

                ShapedGlyph sg;
                sg.glyphId = adv.glyphID;
                sg.relX = penX + static_cast<float>(adv.glyphOffsetX);
                sg.relY = penY + static_cast<float>(adv.glyphOffsetY);
                if (const auto it = atlasTable.find(sg.glyphId); it != atlasTable.end() && it->second.w > 0) {
                    const float rightEdge = sg.relX + static_cast<float>(it->second.offsetX) + static_cast<float>(it->second.w);
                    run.inkRight = std::max(run.inkRight, rightEdge);
                }
                run.glyphs.push_back(sg);
            }
            penX += static_cast<float>(adv.advanceX);
            penY += static_cast<float>(adv.advanceY);
        }
        run.prefixBreaks.push_back({cleaned.size(), run.width});
        return run;
    }

    ShapedRun shapeRun(const std::string& utf8, const UiFontSize size, const uint32_t lineLength) {
        const int sIdx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
        const bool wantBold = (size == UiFontSize::RegularBold || size == UiFontSize::MediumBold);
        if (wantBold) ensureBoldFontLoaded();
        const cobbletext::FontID fontId = (wantBold && boldFont != 0) ? boldFont : primaryFont;
        return shapeWithFont(utf8, fontId, static_cast<double>(pixelSizes[sIdx]), lineLength);
    }

    const ShapedRun& getCachedIcon(const uint32_t codepoint, const float pixelSize) {
        const uint32_t szKey = static_cast<uint32_t>(std::lround(pixelSize * 4.0f));
        const uint64_t key = (static_cast<uint64_t>(codepoint) << 32) | szKey;
        if (const auto it = iconCache.find(key); it != iconCache.end()) {
            return it->second;
        }
        ShapedRun run = shapeWithFont(encodeUtf8Codepoint(codepoint), iconFont, static_cast<double>(pixelSize), 0);
        return iconCache.emplace(key, std::move(run)).first->second;
    }

    const ShapedRun& getCachedSingleLine(const std::string& utf8, const UiFontSize size) {
        const int sIdx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
        auto& cache = lineCache[sIdx];
        if (const auto it = cache.find(utf8); it != cache.end()) {
            return it->second;
        }
        if (cache.size() > 4096) {
            cache.clear();
        }
        ShapedRun run = shapeRun(utf8, size, 0);
        return cache.emplace(utf8, std::move(run)).first->second;
    }

    const ShapedRun& getCachedParagraph(const std::string& utf8, const UiFontSize size, const uint32_t lineLenPx) {
        const int sIdx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
        ParagraphCacheKey key{sIdx, lineLenPx, utf8};
        if (const auto it = paragraphCache.find(key); it != paragraphCache.end()) {
            return it->second;
        }
        if (paragraphCache.size() >= 256) {
            paragraphCache.clear();
        }
        ShapedRun run = shapeRun(utf8, size, lineLenPx);
        return paragraphCache.emplace(std::move(key), std::move(run)).first->second;
    }

    void emitRunQuads(
            const ShapedRun& run,
            const float originX,
            const float originY,
            std::vector<UiGlyphQuad>& outQuads) const {
        if (atlasSize == 0) return;
        const float invAtlas = 1.0f / static_cast<float>(atlasSize);
        for (const ShapedGlyph& sg : run.glyphs) {
            const auto it = atlasTable.find(sg.glyphId);
            if (it == atlasTable.end()) continue;
            const AtlasEntry& e = it->second;
            if (e.w == 0 || e.h == 0) continue;

            const float gx0 = std::floor(originX + sg.relX + static_cast<float>(e.offsetX));
            const float gy0 = std::floor(originY + sg.relY + static_cast<float>(e.offsetY));
            const float gx1 = gx0 + static_cast<float>(e.w);
            const float gy1 = gy0 + static_cast<float>(e.h);
            outQuads.push_back({
                gx0, gy0, gx1, gy1,
                static_cast<float>(e.x) * invAtlas,
                static_cast<float>(e.y) * invAtlas,
                static_cast<float>(e.x + e.w) * invAtlas,
                static_cast<float>(e.y + e.h) * invAtlas
            });
        }
    }
};

UiFontAtlas::UiFontAtlas() : impl_(std::make_unique<Impl>()) {}
UiFontAtlas::~UiFontAtlas() = default;

bool UiFontAtlas::build(
        const std::filesystem::path& fontPath,
        const float dpiScale,
        const std::filesystem::path& iconFontPath,
        const std::vector<std::filesystem::path>& fallbackFontPaths,
        const std::filesystem::path& boldFontPath) {
    impl_->valid = false;
    impl_->dpiScale = std::clamp(dpiScale, 1.0f, 3.0f);
    for (auto& c : impl_->lineCache) c.clear();
    impl_->paragraphCache.clear();
    impl_->iconCache.clear();
    impl_->atlasTable.clear();
    impl_->atlasSize = 512;
    impl_->primaryFont = 0;
    impl_->boldFont = 0;
    impl_->iconFont = 0;
    impl_->pendingFallbackPaths = fallbackFontPaths;
    impl_->fallbackFontsLoaded = fallbackFontPaths.empty();
    impl_->pendingBoldFontPath = boldFontPath;
    impl_->boldFontAttempted = boldFontPath.empty();
    impl_->releaseFreeTypeFaces();

    try {
        if (impl_->ftLib == nullptr) {
            FT_Init_FreeType(&impl_->ftLib);
        }
        impl_->library = std::make_shared<cobbletext::Library>();
        impl_->engine = std::make_unique<cobbletext::Engine>(impl_->library);

        impl_->primaryFont = impl_->loadChainFontFromPath(fontPath);
        if (impl_->primaryFont == 0) {
            impl_->primaryFont = impl_->library->fallbackFont();
        }
        if (!iconFontPath.empty()) {
            impl_->iconFont = impl_->loadFontFromPath(iconFontPath);
        }

        const float baseDip[static_cast<int>(UiFontSize::Count)] = {11.5f, 13.0f, 15.0f, 13.0f, 15.5f};
        for (int i = 0; i < static_cast<int>(UiFontSize::Count); i++) {
            impl_->pixelSizes[i] = std::round(baseDip[i] * impl_->dpiScale);
        }

        // Pre-warm ASCII glyphs for the 3 core UI sizes (bold & CJK/symbol fallback fonts load lazily on demand).
        impl_->valid = true;
        for (int i = 0; i < 3; i++) {
            impl_->shapeRun(
                    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ._-/\\()[]|:+...",
                    static_cast<UiFontSize>(i), 0);
        }
        // Measure true ink cap-height, baseline, descender ("tail"), and line-height from Cobbletext/FreeType.
        for (int i = 0; i < 3; i++) {
            impl_->measureFontMetricsForSize(static_cast<UiFontSize>(i));
        }
        impl_->metrics[static_cast<int>(UiFontSize::RegularBold)] =
                impl_->metrics[static_cast<int>(UiFontSize::Regular)];
        impl_->metrics[static_cast<int>(UiFontSize::MediumBold)] =
                impl_->metrics[static_cast<int>(UiFontSize::Medium)];
        return true;
    } catch (...) {
        impl_->valid = false;
        return false;
    }
}

bool UiFontAtlas::isValid() const { return impl_->valid; }
bool UiFontAtlas::hasIconFont() const { return impl_->valid && impl_->iconFont != 0; }
int UiFontAtlas::atlasWidth() const { return static_cast<int>(impl_->atlasSize); }
int UiFontAtlas::atlasHeight() const { return static_cast<int>(impl_->atlasSize); }
uint64_t UiFontAtlas::atlasGeneration() const { return impl_->atlasGeneration; }
const std::vector<uint8_t>& UiFontAtlas::atlasR8() const { return impl_->atlasPixels; }

float UiFontAtlas::lineHeight(const UiFontSize size) const {
    const int idx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
    return impl_->metrics[idx].lineHeight;
}

float UiFontAtlas::textHeight(const UiFontSize size) const {
    const int idx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
    return impl_->visualSingleLineHeight(impl_->metrics[idx]);
}

float UiFontAtlas::measureWidth(const std::string& utf8, const UiFontSize size) {
    if (!impl_->valid || utf8.empty()) return 0.0f;
    return impl_->getCachedSingleLine(utf8, size).width;
}

UiTextBounds UiFontAtlas::measureText(const std::string& utf8, const UiFontSize size) {
    const int idx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
    UiTextBounds b;
    if (!impl_->valid) return b;
    if (size == UiFontSize::RegularBold || size == UiFontSize::MediumBold) {
        impl_->ensureBoldFontLoaded();
    }
    const Impl::FontMetrics& fm = impl_->metrics[idx];
    b.lineHeight = fm.lineHeight;
    b.capHeight = fm.capHeight;
    b.descender = fm.descender;
    b.height = impl_->visualSingleLineHeight(fm);
    if (!utf8.empty()) {
        const Impl::ShapedRun& run = impl_->getCachedSingleLine(utf8, size);
        b.width = std::ceil(std::max(run.width, run.inkRight));
    }
    return b;
}

UiTextBounds UiFontAtlas::measureParagraph(
        const std::string& utf8, const UiFontSize size, const float maxWidthPx) {
    const int idx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
    UiTextBounds b;
    if (!impl_->valid || utf8.empty()) return b;
    if (size == UiFontSize::RegularBold || size == UiFontSize::MediumBold) {
        impl_->ensureBoldFontLoaded();
    }
    const Impl::FontMetrics& fm = impl_->metrics[idx];
    const uint32_t lineLen = static_cast<uint32_t>(std::max(1.0f, std::floor(maxWidthPx)));
    const Impl::ShapedRun& run = impl_->getCachedParagraph(utf8, size, lineLen);
    b.width = std::ceil(std::max(run.width, run.inkRight));
    b.lineHeight = fm.lineHeight;
    b.capHeight = fm.capHeight;
    b.descender = fm.descender;
    const float extraLinesH = std::max(0.0f, run.height - fm.lineHeight);
    b.height = std::ceil(extraLinesH + fm.capHeight + fm.descender * UI_TEXT_DESCENDER_WEIGHT);
    return b;
}

std::string UiFontAtlas::truncateToWidth(const std::string& utf8, const UiFontSize size, const float maxWidthPx) {
    if (!impl_->valid || utf8.empty() || maxWidthPx <= 4.0f) return {};
    static const std::string ellipsis = "...";
    const float ellipsisW = measureWidth(ellipsis, size);

    const Impl::ShapedRun& fullRun = impl_->getCachedSingleLine(utf8, size);
    if (fullRun.width <= maxWidthPx) return utf8;
    if (ellipsisW >= maxWidthPx) return {};

    // Fast path: O(log N) lookup in the cached full-string cluster advance table — zero HarfBuzz/ICU calls
    // and zero transient substring insertions into lineCache during live window resizing.
    if (fullRun.monotonicLtr && !fullRun.prefixBreaks.empty()) {
        const float budget = maxWidthPx - ellipsisW;
        size_t bestBytes = 0;
        for (const Impl::PrefixBreak& br : fullRun.prefixBreaks) {
            if (br.widthPx <= budget) {
                bestBytes = br.utf8Bytes;
            } else {
                break;
            }
        }
        if (bestBytes >= fullRun.cleaned.size()) return fullRun.cleaned;
        std::string out;
        out.reserve(bestBytes + ellipsis.size());
        out.append(fullRun.cleaned, 0, bestBytes);
        out.append(ellipsis);
        return out;
    }

    // Fallback for non-monotonic / RTL text.
    std::vector<size_t> boundaries;
    boundaries.reserve(utf8.size() + 1);
    for (size_t i = 0; i < utf8.size(); i++) {
        const unsigned char c = static_cast<unsigned char>(utf8[i]);
        if ((c & 0xC0u) != 0x80u) {
            boundaries.push_back(i);
        }
    }
    boundaries.push_back(utf8.size());

    size_t lo = 0;
    size_t hi = boundaries.size() - 1;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo + 1) / 2;
        const std::string candidate = utf8.substr(0, boundaries[mid]) + ellipsis;
        if (measureWidth(candidate, size) <= maxWidthPx) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return utf8.substr(0, boundaries[lo]) + ellipsis;
}

void UiFontAtlas::layoutText(
        const std::string& utf8,
        const UiFontSize size,
        const float startX,
        const float topY,
        const float boxHeight,
        const bool verticallyCentered,
        std::vector<UiGlyphQuad>& outQuads) {
    if (!impl_->valid || utf8.empty()) return;
    const Impl::ShapedRun& run = impl_->getCachedSingleLine(utf8, size);
    const int idx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
    const Impl::FontMetrics& fm = impl_->metrics[idx];
    const float visualH = fm.capHeight + fm.descender * UI_TEXT_DESCENDER_WEIGHT;
    const float originY = verticallyCentered
            ? std::round(topY + (boxHeight - visualH) * 0.5f - fm.capTop)
            : std::round(topY - fm.capTop);
    impl_->emitRunQuads(run, std::round(startX), originY, outQuads);
}

void UiFontAtlas::layoutIconGlyph(
        const uint32_t codepoint,
        const float pixelSize,
        const float centerX,
        const float centerY,
        std::vector<UiGlyphQuad>& outQuads) {
    if (!impl_->valid || impl_->iconFont == 0 || impl_->atlasSize == 0) return;
    const Impl::ShapedRun& run = impl_->getCachedIcon(codepoint, pixelSize);
    if (run.glyphs.empty()) return;

    const float invAtlas = 1.0f / static_cast<float>(impl_->atlasSize);
    for (const Impl::ShapedGlyph& sg : run.glyphs) {
        const auto it = impl_->atlasTable.find(sg.glyphId);
        if (it == impl_->atlasTable.end()) continue;
        const Impl::AtlasEntry& e = it->second;
        if (e.w == 0 || e.h == 0) continue;

        const float gw = static_cast<float>(e.w);
        const float gh = static_cast<float>(e.h);
        const float gx0 = std::floor(centerX - gw * 0.5f + 0.5f);
        const float gy0 = std::floor(centerY - gh * 0.5f + 0.5f);
        outQuads.push_back({
            gx0, gy0, gx0 + gw, gy0 + gh,
            static_cast<float>(e.x) * invAtlas,
            static_cast<float>(e.y) * invAtlas,
            static_cast<float>(e.x + e.w) * invAtlas,
            static_cast<float>(e.y + e.h) * invAtlas
        });
    }
}

float UiFontAtlas::layoutParagraph(
        const std::string& utf8,
        const UiFontSize size,
        const float startX,
        const float startY,
        const float maxWidthPx,
        std::vector<UiGlyphQuad>& outQuads) {
    if (!impl_->valid || utf8.empty()) return 0.0f;
    const uint32_t lineLen = static_cast<uint32_t>(std::max(1.0f, std::floor(maxWidthPx)));
    const Impl::ShapedRun& run = impl_->getCachedParagraph(utf8, size, lineLen);
    const int idx = std::clamp(static_cast<int>(size), 0, static_cast<int>(UiFontSize::Count) - 1);
    const Impl::FontMetrics& fm = impl_->metrics[idx];
    impl_->emitRunQuads(run, std::round(startX), std::round(startY - fm.capTop), outQuads);
    const float extraLinesH = std::max(0.0f, run.height - fm.lineHeight);
    return std::ceil(extraLinesH + fm.capHeight + fm.descender * UI_TEXT_DESCENDER_WEIGHT);
}
