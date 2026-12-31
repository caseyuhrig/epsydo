#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

enum class UiFontSize : int {
    Small = 0,        // ~11.5 DIP (tile captions, status bar)
    Regular = 1,      // ~13.0 DIP (tabs, breadcrumbs, command bar, nav tree)
    Medium = 2,       // ~15.0 DIP (headers)
    RegularBold = 3,  // ~13.0 DIP bold
    MediumBold = 4,   // ~15.5 DIP bold (TV show tile title overlays)
    Count = 5,
};

// Fraction of the font's descender ("tail" below baseline, e.g. 'g'/'p'/'y'/'q') added to
// visual text bounding-box height and vertical centering:
//   0.0f = cap-height only (no tail allowance)
//   0.5f = cap-height + half tail distance (balanced optical centering + tail room)
//   1.0f = full cap-height + full tail distance
inline constexpr float UI_TEXT_DESCENDER_WEIGHT = 0.5f;

struct UiTextBounds {
    float width = 0.0f;       // Visual bounding width in pixels (covers advance and rightmost glyph ink)
    float height = 0.0f;      // Visual bounding height (capHeight + descender * UI_TEXT_DESCENDER_WEIGHT)
    float lineHeight = 0.0f;  // Full typographic line height (for multi-line row stepping)
    float capHeight = 0.0f;   // Visual height of uppercase letters ("H")
    float descender = 0.0f;   // Tail distance below baseline (bottom of 'g'/'p'/'y'/'q' - baseline)
};

struct UiGlyphQuad {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
};

// Cross-platform complex text shaping, line-wrapping, and dynamic R8 glyph atlas
// backed by Cobbletext (FreeType + HarfBuzz + ICU).
class UiFontAtlas {
public:
    UiFontAtlas();
    ~UiFontAtlas();

    UiFontAtlas(const UiFontAtlas&) = delete;
    UiFontAtlas& operator=(const UiFontAtlas&) = delete;

    // Initializes Cobbletext and loads the primary UI font (plus optional icon, fallback, & bold fonts) at the given DPI scale.
    bool build(
            const std::filesystem::path& fontPath,
            float dpiScale,
            const std::filesystem::path& iconFontPath = {},
            const std::vector<std::filesystem::path>& fallbackFontPaths = {},
            const std::filesystem::path& boldFontPath = {});

    bool isValid() const;
    bool hasIconFont() const;
    int atlasWidth() const;
    int atlasHeight() const;
    uint64_t atlasGeneration() const;
    const std::vector<uint8_t>& atlasR8() const;

    float lineHeight(UiFontSize size) const;
    float textHeight(UiFontSize size) const;
    // Advance width for caret / cursor / selection positioning.
    float measureWidth(const std::string& utf8, UiFontSize size);
    // Visual bounding box (width + height including descender * UI_TEXT_DESCENDER_WEIGHT) for UI layout.
    UiTextBounds measureText(const std::string& utf8, UiFontSize size);
    // Visual bounding box for a word-wrapped paragraph at maxWidthPx.
    UiTextBounds measureParagraph(const std::string& utf8, UiFontSize size, float maxWidthPx);
    std::string truncateToWidth(const std::string& utf8, UiFontSize size, float maxWidthPx);

    // Appends positioned single-line glyph quads (screen pixels, Y-down).
    void layoutText(
            const std::string& utf8,
            UiFontSize size,
            float startX,
            float topY,
            float boxHeight,
            bool verticallyCentered,
            std::vector<UiGlyphQuad>& outQuads);

    // Appends a single centered icon glyph from the loaded icon font (e.g. Segoe Fluent Icons).
    void layoutIconGlyph(
            uint32_t codepoint,
            float pixelSize,
            float centerX,
            float centerY,
            std::vector<UiGlyphQuad>& outQuads);

    // Appends positioned multi-line word-wrapped paragraph quads (returns total height).
    float layoutParagraph(
            const std::string& utf8,
            UiFontSize size,
            float startX,
            float startY,
            float maxWidthPx,
            std::vector<UiGlyphQuad>& outQuads);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
