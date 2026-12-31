#pragma once

#include "core/file_utils.hpp"
#include "ui/window_helpers.hpp"

#include <filament/TextureSampler.h>
#include <filament/VertexBuffer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Thumbnail grid GPU cache sizing & runtime-configurable layout.
// 252 dynamic 512x512 layers keep array depth strictly < 256 (guaranteed on every Vulkan GPU,
// ~355 MB VRAM). When cellSize <= 256, each 512x512 layer packs 2x2 crisp 256x256 mipmapped
// quadrants for 1,008 concurrent GPU thumbnail slots (easily covering a full 4K Compact grid
// plus lookahead); when cellSize > 256, full 512x512 layers provide 252 retina-sharp slots.
// The final 3 reserved layers hold the active hover video/audio preview and reusable placeholders.
constexpr uint32_t THUMB_GPU_LAYERS = 255;
constexpr uint32_t THUMB_DYNAMIC_LAYERS = THUMB_GPU_LAYERS - 3;
constexpr uint32_t THUMB_QUADRANTS_PER_LAYER = 4;
constexpr uint32_t THUMB_DYNAMIC_SLOTS = THUMB_DYNAMIC_LAYERS * THUMB_QUADRANTS_PER_LAYER;  // 1008
constexpr uint32_t THUMB_GPU_SLOTS = THUMB_DYNAMIC_SLOTS;
constexpr uint32_t THUMB_VIDEO_PREVIEW_LAYER = THUMB_GPU_LAYERS - 3;
constexpr uint32_t THUMB_LOADING_LAYER = THUMB_GPU_LAYERS - 2;
constexpr uint32_t THUMB_FAILED_LAYER = THUMB_GPU_LAYERS - 1;
constexpr uint8_t THUMB_TEXTURE_MIP_LEVELS = 4;  // 512, 256, 128, 64 on the GPU array texture
constexpr int THUMB_PACKED_CELL_THRESHOLD = 256;

inline filament::TextureSampler thumbArraySampler() {
    filament::TextureSampler sampler(
            filament::TextureSampler::MinFilter::LINEAR_MIPMAP_LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
    return sampler;
}

struct ThumbLayout {
    int cellSize = 216;
    int pageMargin = 1;       // 1px black border around the entire thumbnail screen
    int thumbGap = 1;         // 1px black line between all images
    int thumbBorder = 1;      // 1px selection line around the selected image
    int scrollbarWidth = 8;
    int scrollbarPad = 4;

    int scrollbarSpace() const { return scrollbarWidth + scrollbarPad * 2; }
};

struct ThumbVertex {
    float x, y, z;
    float r, g, b, a;
    float u, v;
    float layer, textured;
};

inline void configureThumbVertex(filament::VertexBuffer::Builder& b) {
    b.attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
            offsetof(ThumbVertex, x), sizeof(ThumbVertex))
     .attribute(filament::VertexAttribute::COLOR, 0, filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(ThumbVertex, r), sizeof(ThumbVertex))
     .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(ThumbVertex, u), sizeof(ThumbVertex))
     .attribute(filament::VertexAttribute::UV1, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(ThumbVertex, layer), sizeof(ThumbVertex));
}

struct ThumbGpuSlot {
    bool occupied = false;
    bool packedQuadrant = false;  // false = full 512x512 layer (slot % 4 == 0); true = 256x256 quadrant
    uint64_t folderGeneration = 0;
    size_t fileIndex = 0;
    std::string pathKey;
    int width = 0;
    int height = 0;
    bool bottomIsLight = false;
    bool isFullFrameThumb = false;
    bool fromMediaArt = false;
    bool isMoviePoster = false;
    file_utils::FileStamp fileStamp;
    uint64_t lastUsedTick = 0;

    static uint32_t layerOf(const uint32_t slotIdx) { return slotIdx / THUMB_QUADRANTS_PER_LAYER; }
    static uint32_t quadOf(const uint32_t slotIdx) { return slotIdx % THUMB_QUADRANTS_PER_LAYER; }
    static uint32_t slotOf(const uint32_t layer, const uint32_t quad) {
        return layer * THUMB_QUADRANTS_PER_LAYER + quad;
    }
    static int quadOriginX(const uint32_t quad) { return (quad & 1u) ? 256 : 0; }
    static int quadOriginY(const uint32_t quad) { return (quad & 2u) ? 256 : 0; }
};

struct ThumbTileBox {
    float x = 0.0f;
    float y = 0.0f;   // Content-space top Y (>= 0)
    float w = 1.0f;
    float h = 1.0f;
    int row = 0;
};

struct ThumbRowSpan {
    size_t startIdx = 0;
    size_t endIdx = 0;
    float y0 = 0.0f;
    float y1 = 0.0f;
};

struct ThumbGridMetrics {
    int fbWidth = 1;
    int fbHeight = 1;
    int gridX = 0;
    int gridY = 0;
    int gridW = 1;
    int gridH = 1;
    int cols = 1;
    int rows = 0;
    int visibleRows = 1;
    int stepX = 1;
    int stepY = 1;
    int gridLeft = 0;
    double maxScrollY = 0.0;
    bool galleryMode = false;
    std::vector<ThumbTileBox> tiles;
    std::vector<ThumbRowSpan> rowSpans;

    ThumbTileBox tileAt(const size_t idx, const int cellSize, const int pad) const {
        if (galleryMode && idx < tiles.size()) {
            return tiles[idx];
        }
        const int row = static_cast<int>(idx / static_cast<size_t>(std::max(1, cols)));
        const int col = static_cast<int>(idx % static_cast<size_t>(std::max(1, cols)));
        return {
            static_cast<float>(gridLeft + col * stepX),
            static_cast<float>(pad + row * stepY),
            static_cast<float>(cellSize),
            static_cast<float>(cellSize),
            row
        };
    }

    void rowRange(const int row, const size_t totalFiles, size_t& outStart, size_t& outEnd) const {
        if (galleryMode) {
            if (row >= 0 && static_cast<size_t>(row) < rowSpans.size()) {
                outStart = rowSpans[static_cast<size_t>(row)].startIdx;
                outEnd = std::min(totalFiles, rowSpans[static_cast<size_t>(row)].endIdx);
                return;
            }
            outStart = 0;
            outEnd = 0;
            return;
        }
        outStart = static_cast<size_t>(std::max(0, row)) * static_cast<size_t>(std::max(1, cols));
        outEnd = std::min(totalFiles, outStart + static_cast<size_t>(std::max(1, cols)));
    }

    void visibleRowRange(const double scrollY, const int pad, int& outFirst, int& outLast) const {
        if (rows <= 0) {
            outFirst = 0;
            outLast = -1;
            return;
        }
        if (galleryMode && !rowSpans.empty()) {
            const float viewTop = static_cast<float>(scrollY);
            const float viewBot = static_cast<float>(scrollY) + static_cast<float>(gridH);
            auto itFirst = std::lower_bound(
                    rowSpans.begin(), rowSpans.end(), viewTop,
                    [](const ThumbRowSpan& s, const float y) { return s.y1 < y; });
            const int first = (itFirst == rowSpans.end())
                    ? std::max(0, rows - 1)
                    : static_cast<int>(std::distance(rowSpans.begin(), itFirst));
            int last = first;
            while (last + 1 < rows && rowSpans[static_cast<size_t>(last + 1)].y0 <= viewBot) {
                last++;
            }
            outFirst = std::clamp(first, 0, rows - 1);
            outLast = std::clamp(last, outFirst, rows - 1);
            return;
        }
        outFirst = std::clamp(static_cast<int>((scrollY - pad) / std::max(1, stepY)), 0, rows - 1);
        outLast = std::clamp(static_cast<int>((scrollY + gridH - pad) / std::max(1, stepY)), outFirst, rows - 1);
    }
};

inline WindowRect centeredThumbWindowRect(
        const size_t itemCount, const MonitorBounds& monitor, const ThumbLayout& layout) {
    const int maxW = std::max(MIN_WINDOW_SIZE, static_cast<int>(std::lround(monitor.width * MAX_FIT_SCREEN_FRACTION)));
    const int maxH = std::max(MIN_WINDOW_SIZE, static_cast<int>(std::lround(monitor.height * MAX_FIT_SCREEN_FRACTION)));
    if (itemCount == 0) {
        return centeredWindowRect(DEFAULT_WINDOW_WIDTH, DEFAULT_WINDOW_HEIGHT, monitor);
    }

    const int stepX = std::max(1, layout.cellSize + layout.thumbGap);
    const int stepY = std::max(1, layout.cellSize + layout.thumbGap);
    const int maxCols = std::max(1, (maxW - 2 * layout.pageMargin + layout.thumbGap) / stepX);
    const int maxRows = std::max(1, (maxH - 2 * layout.pageMargin + layout.thumbGap) / stepY);
    const size_t maxCapacity = static_cast<size_t>(maxCols) * static_cast<size_t>(maxRows);

    if (itemCount > maxCapacity) {
        const int scrollCols = std::max(
                1, (maxW - 2 * layout.pageMargin - layout.scrollbarSpace() + layout.thumbGap) / stepX);
        WindowRect rect;
        rect.width = std::clamp(
                2 * layout.pageMargin + scrollCols * layout.cellSize + (scrollCols - 1) * layout.thumbGap + layout.scrollbarSpace(),
                MIN_WINDOW_SIZE, maxW);
        rect.height = std::clamp(
                2 * layout.pageMargin + maxRows * layout.cellSize + (maxRows - 1) * layout.thumbGap,
                MIN_WINDOW_SIZE, maxH);
        rect.x = monitor.x + (monitor.width - rect.width) / 2;
        rect.y = monitor.y + (monitor.height - rect.height) / 2;
        return rect;
    }

    // Pick a (cols, rows) grid that fits without scrolling, closely matches the monitor's aspect ratio,
    // and minimizes empty trailing slots.
    const double targetAspect = static_cast<double>(std::max(1, monitor.width))
            / static_cast<double>(std::max(1, monitor.height));
    const int upperCols = std::min(maxCols, static_cast<int>(itemCount));
    int bestCols = upperCols;
    int bestRows = 1;
    double bestScore = 1e9;

    for (int cols = 1; cols <= upperCols; cols++) {
        const int rows = static_cast<int>((itemCount + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols));
        if (rows > maxRows) continue;

        const int winW = 2 * layout.pageMargin + cols * layout.cellSize + (cols - 1) * layout.thumbGap;
        const int winH = 2 * layout.pageMargin + rows * layout.cellSize + (rows - 1) * layout.thumbGap;
        if (winW > maxW || winH > maxH) continue;

        const double aspect = static_cast<double>(winW) / static_cast<double>(winH);
        const double aspectPenalty = std::abs(std::log(aspect / targetAspect));
        const size_t capacity = static_cast<size_t>(cols) * static_cast<size_t>(rows);
        const double wastePenalty = static_cast<double>(capacity - itemCount) / static_cast<double>(capacity);
        const double score = aspectPenalty + 1.2 * wastePenalty;

        if (score < bestScore) {
            bestScore = score;
            bestCols = cols;
            bestRows = rows;
        }
    }

    WindowRect rect;
    rect.width = std::clamp(2 * layout.pageMargin + bestCols * layout.cellSize + (bestCols - 1) * layout.thumbGap,
            MIN_WINDOW_SIZE, maxW);
    rect.height = std::clamp(2 * layout.pageMargin + bestRows * layout.cellSize + (bestRows - 1) * layout.thumbGap,
            MIN_WINDOW_SIZE, maxH);
    rect.x = monitor.x + (monitor.width - rect.width) / 2;
    rect.y = monitor.y + (monitor.height - rect.height) / 2;
    return rect;
}
