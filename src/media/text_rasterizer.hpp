#pragma once

#include <cstdint>
#include <string>

namespace media {

// Cross-platform anti-aliased UTF-8 text rasterizer onto an RGBA8 buffer backed by
// Cobbletext (FreeType + HarfBuzz + ICU). Safe to call from background worker threads.
void drawCenteredTextOnRgba(
        uint8_t* rgba, int imgWidth, int imgHeight,
        int rectLeft, int rectTop, int rectRight, int rectBottom,
        const std::string& utf8Text, int pixelHeight, bool bold,
        uint8_t r, uint8_t g, uint8_t b, bool wordWrap);

}  // namespace media
