#include "explorer/thumb_grid_controller.hpp"
#include "explorer/explorer_window.hpp"
#include "core/settings.hpp"

#include <filament/Engine.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/Scene.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>
#include <math/vec3.h>

#include <GLFW/glfw3.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using filament::math::float3;

// =============================================================================
// Thumbnail GPU grid: layout metrics, scheduling, texture upload, mesh & selection
// =============================================================================

void ThumbGridController::adjustCellSize(const int deltaPx) {
    if (!win_.thumbnailMode || deltaPx == 0) return;
    const int next = std::clamp(win_.thumbLayout.cellSize + deltaPx, 96, 512);
    if (next == win_.thumbLayout.cellSize) return;

    const int fbW = win_.active().viewportWidth;
    const int fbH = win_.active().viewportHeight;
    const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;

    // Keep the tile under the cursor (or top visible tile) anchored in place while scaling
    // instead of scrolling/jumping back to thumbSelected.
    std::optional<size_t> anchorIdx;
    double anchorOffsetFromGridTop = 0.0;
    if (!win_.thumbFiles.empty() && fbW > 0 && fbH > 0) {
        const ThumbGridMetrics oldM = computeMetrics(fbW, fbH);
        if (win_.activeWindow() != nullptr) {
            double cx = 0.0, cy = 0.0;
            glfwGetCursorPos(win_.activeWindow(), &cx, &cy);
            const int hit = hitTest(static_cast<int>(cx), static_cast<int>(cy));
            if (hit >= 0 && static_cast<size_t>(hit) < win_.thumbFiles.size()) {
                anchorIdx = static_cast<size_t>(hit);
            }
        }
        if (!anchorIdx.has_value()) {
            int firstRow = 0, lastRow = -1;
            oldM.visibleRowRange(win_.thumbScrollY, pad, firstRow, lastRow);
            if (lastRow >= firstRow) {
                size_t rowStart = 0, rowEnd = 0;
                oldM.rowRange(firstRow, win_.thumbFiles.size(), rowStart, rowEnd);
                if (rowStart < win_.thumbFiles.size()) {
                    anchorIdx = rowStart;
                }
            }
        }
        if (anchorIdx.has_value()) {
            const ThumbTileBox oldBox = oldM.tileAt(*anchorIdx, win_.thumbLayout.cellSize, pad);
            anchorOffsetFromGridTop = static_cast<double>(oldBox.y) - win_.thumbScrollY;
        }
    }

    win_.thumbLayout.cellSize = next;
    win_.nav.updateFolderSettings([next](AppSettings& s) { s.thumbCellSize = next; });

    if (!win_.thumbFiles.empty() && fbW > 0 && fbH > 0) {
        const ThumbGridMetrics newM = computeMetrics(fbW, fbH);
        if (anchorIdx.has_value()) {
            const ThumbTileBox newBox = newM.tileAt(*anchorIdx, win_.thumbLayout.cellSize, pad);
            win_.thumbScrollY = std::clamp(
                    static_cast<double>(newBox.y) - anchorOffsetFromGridTop,
                    0.0, newM.maxScrollY);
        } else {
            win_.thumbScrollY = std::clamp(win_.thumbScrollY, 0.0, newM.maxScrollY);
        }
    }

    win_.thumbQueueDirty = true;
    win_.thumbGridDirty = true;
    win_.starDirty = true;
    win_.needsRender = true;
}

void ThumbGridController::populateAspectRatios(const bool probeUncachedImages) {
    win_.thumbAspectRatios.assign(win_.thumbFiles.size(), 1.0f);
    int probedCount = 0;
    for (size_t i = 0; i < win_.thumbFiles.size(); i++) {
        if (win_.isThumbDirectory(i)) {
            win_.thumbAspectRatios[i] = 1.0f;
            continue;
        }
        if (const auto slotIt = win_.thumbFileToSlot.find(i); slotIt != win_.thumbFileToSlot.end()) {
            const ThumbGpuSlot& slot = win_.thumbGpuSlots[slotIt->second];
            if (slot.isFullFrameThumb && slot.width > 0 && slot.height > 0) {
                const float ar = std::clamp(
                        static_cast<float>(slot.width) / static_cast<float>(slot.height), 0.45f, 2.8f);
                win_.thumbAspectRatios[i] = ar;
                if (win_.shared != nullptr && !slot.pathKey.empty()) {
                    win_.shared->cacheAspectRatio(slot.pathKey, ar);
                }
                continue;
            }
        }
        const std::string key = utf8FromPath(win_.thumbFiles[i]);
        if (win_.shared != nullptr) {
            if (const auto it = win_.shared->aspectRatioCache.find(key); it != win_.shared->aspectRatioCache.end()) {
                win_.thumbAspectRatios[i] = it->second;
                continue;
            }
        }
        if (probeUncachedImages && probedCount < 48 && FolderIndex::isSupportedImageExtension(win_.thumbFiles[i])) {
            int w = 0, h = 0, ch = 0;
            if (probeImageDimensions(win_.thumbFiles[i], w, h, ch) && w > 0 && h > 0) {
                const float ar = std::clamp(
                        static_cast<float>(w) / static_cast<float>(h), 0.45f, 2.8f);
                win_.thumbAspectRatios[i] = ar;
                if (win_.shared != nullptr) {
                    win_.shared->cacheAspectRatio(key, ar);
                }
            }
            probedCount++;
        }
    }
    win_.thumbAspectGen++;
    win_.cachedGalleryValid = false;
}

ThumbGridMetrics ThumbGridController::computeMetrics(const int fbWidth, const int fbHeight) const {
    const int gx = win_.explorerRegions.gridRect.valid()
            ? std::max(0, static_cast<int>(std::lround(win_.explorerRegions.gridRect.x0)))
            : 0;
    const int gy = win_.explorerRegions.gridRect.valid()
            ? std::max(0, static_cast<int>(std::lround(win_.explorerRegions.gridRect.y0)))
            : 0;
    const int gw = win_.explorerRegions.gridRect.valid()
            ? std::max(1, static_cast<int>(std::lround(win_.explorerRegions.gridRect.width())))
            : std::max(1, fbWidth);
    const int gh = win_.explorerRegions.gridRect.valid()
            ? std::max(1, static_cast<int>(std::lround(win_.explorerRegions.gridRect.height())))
            : std::max(1, fbHeight);
    const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;

    if (win_.thumbGalleryMode) {
        if (win_.cachedGalleryValid &&
            win_.cachedGalleryFbW == fbWidth &&
            win_.cachedGalleryFbH == fbHeight &&
            win_.cachedGalleryGridX == gx &&
            win_.cachedGalleryGridW == gw &&
            win_.cachedGalleryGridH == gh &&
            win_.cachedGalleryCellSize == win_.thumbLayout.cellSize &&
            win_.cachedGalleryChrome == win_.explorerChromeVisible &&
            win_.cachedGalleryFolderGen == win_.thumbFolderGen &&
            win_.cachedGalleryAspectGen == win_.thumbAspectGen &&
            win_.cachedGalleryFileCount == win_.thumbFiles.size() &&
            win_.cachedGalleryDirCount == win_.thumbDirCount) {
            return win_.cachedGalleryMetrics;
        }

        auto buildGalleryWithReserve = [&](const int rightReserve) {
            ThumbGridMetrics m;
            m.fbWidth = std::max(1, fbWidth);
            m.fbHeight = std::max(1, fbHeight);
            m.gridX = gx;
            m.gridY = gy;
            m.gridW = gw;
            m.gridH = gh;
            m.galleryMode = true;
            m.stepX = std::max(1, win_.thumbLayout.cellSize + win_.thumbLayout.thumbGap);
            m.stepY = std::max(1, win_.thumbLayout.cellSize + win_.thumbLayout.thumbGap);
            m.gridLeft = gx + pad;

            const float gap = static_cast<float>(win_.thumbLayout.thumbGap);
            const float targetH = static_cast<float>(win_.thumbLayout.cellSize);
            const float usableW = std::max(targetH, static_cast<float>(gw - 2 * pad - rightReserve));
            m.cols = std::max(1, static_cast<int>(std::floor((usableW + gap) / (targetH + gap))));
            m.visibleRows = std::max(1, static_cast<int>(std::floor((static_cast<float>(gh - 2 * pad) + gap) / (targetH + gap))));

            const size_t n = win_.thumbFiles.size();
            m.tiles.resize(n);
            float curY = static_cast<float>(pad);

            auto emitRow = [&](const size_t start, const size_t end, const float rowH, const bool justifyToEdge) {
                if (end <= start) return;
                const int rowIdx = static_cast<int>(m.rowSpans.size());
                const float hRounded = std::max(40.0f, std::round(rowH));
                float x = static_cast<float>(m.gridLeft);
                const float rightEdge = static_cast<float>(m.gridLeft) + usableW;
                for (size_t i = start; i < end; i++) {
                    const float ar = (i < win_.thumbAspectRatios.size()) ? win_.thumbAspectRatios[i] : 1.0f;
                    float w = std::max(36.0f, std::round(ar * hRounded));
                    if (justifyToEdge && i + 1 == end) {
                        w = std::max(36.0f, rightEdge - x);
                    }
                    m.tiles[i] = {x, curY, w, hRounded, rowIdx};
                    x += w + gap;
                }
                m.rowSpans.push_back({start, end, curY, curY + hRounded});
                curY += hRounded + gap;
            };

            // Folders and files flow together continuously in Google Photos-style justified rows
            // (folders first at 1:1 aspect ratio, followed immediately by files with no blank gap).
            size_t rowStart = 0;
            float sumAr = 0.0f;
            for (size_t i = 0; i < n; i++) {
                const float ar = (i < win_.thumbAspectRatios.size()) ? win_.thumbAspectRatios[i] : 1.0f;
                sumAr += ar;
                const size_t count = i - rowStart + 1;
                const float naturalW = sumAr * targetH + static_cast<float>(count - 1) * gap;
                if (naturalW >= usableW) {
                    const float availForMedia = std::max(48.0f, usableW - static_cast<float>(count - 1) * gap);
                    const float exactH = std::clamp(availForMedia / std::max(0.2f, sumAr),
                            targetH * 0.56f, targetH * 1.48f);
                    emitRow(rowStart, i + 1, exactH, /*justifyToEdge=*/true);
                    rowStart = i + 1;
                    sumAr = 0.0f;
                }
            }
            if (rowStart < n) {
                const size_t count = n - rowStart;
                const float naturalW = sumAr * targetH + static_cast<float>(count - 1) * gap;
                // If the final row is nearly full (>82%), gently justify it; otherwise keep targetH.
                if (naturalW >= usableW * 0.82f) {
                    const float availForMedia = std::max(48.0f, usableW - static_cast<float>(count - 1) * gap);
                    const float exactH = std::clamp(availForMedia / std::max(0.2f, sumAr),
                            targetH * 0.72f, targetH * 1.25f);
                    emitRow(rowStart, n, exactH, /*justifyToEdge=*/true);
                } else {
                    emitRow(rowStart, n, targetH, /*justifyToEdge=*/false);
                }
            }

            m.rows = static_cast<int>(m.rowSpans.size());
            const double contentH = m.rowSpans.empty()
                    ? static_cast<double>(gh)
                    : static_cast<double>(m.rowSpans.back().y1 + static_cast<float>(pad));
            m.maxScrollY = std::max(0.0, contentH - static_cast<double>(gh));
            return m;
        };

        ThumbGridMetrics noBar = buildGalleryWithReserve(0);
        ThumbGridMetrics finalM = (noBar.maxScrollY <= 0.0)
                ? std::move(noBar)
                : buildGalleryWithReserve(win_.thumbLayout.scrollbarSpace());
        win_.cachedGalleryMetrics = finalM;
        win_.cachedGalleryValid = true;
        win_.cachedGalleryFbW = fbWidth;
        win_.cachedGalleryFbH = fbHeight;
        win_.cachedGalleryGridX = gx;
        win_.cachedGalleryGridW = gw;
        win_.cachedGalleryGridH = gh;
        win_.cachedGalleryCellSize = win_.thumbLayout.cellSize;
        win_.cachedGalleryChrome = win_.explorerChromeVisible;
        win_.cachedGalleryFolderGen = win_.thumbFolderGen;
        win_.cachedGalleryAspectGen = win_.thumbAspectGen;
        win_.cachedGalleryFileCount = win_.thumbFiles.size();
        win_.cachedGalleryDirCount = win_.thumbDirCount;
        return finalM;
    }

    auto layoutWithReserve = [&](const int rightReserve) {
        ThumbGridMetrics m;
        m.fbWidth = std::max(1, fbWidth);
        m.fbHeight = std::max(1, fbHeight);
        m.gridX = gx;
        m.gridY = gy;
        m.gridW = gw;
        m.gridH = gh;
        m.stepX = std::max(1, win_.thumbLayout.cellSize + win_.thumbLayout.thumbGap);
        m.stepY = std::max(1, win_.thumbLayout.cellSize + win_.thumbLayout.thumbGap);

        const int usableW = std::max(win_.thumbLayout.cellSize, gw - 2 * pad - rightReserve);
        m.cols = std::max(1, (usableW + win_.thumbLayout.thumbGap) / m.stepX);
        const int totalGridW = m.cols * win_.thumbLayout.cellSize + (m.cols - 1) * win_.thumbLayout.thumbGap;
        m.gridLeft = gx + (win_.explorerChromeVisible
                ? pad
                : std::max(pad, (gw - rightReserve - totalGridW) / 2));

        m.rows = win_.thumbFiles.empty()
                ? 0
                : static_cast<int>((win_.thumbFiles.size() + static_cast<size_t>(m.cols) - 1) / static_cast<size_t>(m.cols));
        m.visibleRows = std::max(1, (gh - 2 * pad + win_.thumbLayout.thumbGap) / m.stepY);

        const int contentH = m.rows == 0
                ? gh
                : (2 * pad + m.rows * win_.thumbLayout.cellSize + std::max(0, m.rows - 1) * win_.thumbLayout.thumbGap);
        m.maxScrollY = std::max(0.0, static_cast<double>(contentH - gh));
        return m;
    };

    ThumbGridMetrics noBar = layoutWithReserve(0);
    if (noBar.maxScrollY <= 0.0) {
        return noBar;
    }
    return layoutWithReserve(win_.thumbLayout.scrollbarSpace());
}

int ThumbGridController::hitTest(const int clientX, const int clientY) const {
    if (!win_.thumbnailMode || win_.thumbFiles.empty()) return -1;
    const int fbWidth = win_.active().viewportWidth;
    const int fbHeight = win_.active().viewportHeight;
    if (fbWidth <= 0 || fbHeight <= 0) return -1;
    if (win_.explorerRegions.gridRect.valid() &&
        !win_.explorerRegions.gridRect.contains(static_cast<float>(clientX), static_cast<float>(clientY))) {
        return -1;
    }

    const ThumbGridMetrics m = computeMetrics(fbWidth, fbHeight);
    const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;
    const double contentY = static_cast<double>(clientY - m.gridY) + win_.thumbScrollY;
    if (m.galleryMode) {
        int firstRow = 0, lastRow = -1;
        m.visibleRowRange(win_.thumbScrollY, pad, firstRow, lastRow);
        const float px = static_cast<float>(clientX);
        const float py = static_cast<float>(contentY);
        for (int row = firstRow; row <= lastRow; row++) {
            size_t rStart = 0, rEnd = 0;
            m.rowRange(row, win_.thumbFiles.size(), rStart, rEnd);
            for (size_t idx = rStart; idx < rEnd; idx++) {
                const ThumbTileBox b = m.tileAt(idx, win_.thumbLayout.cellSize, pad);
                if (px >= b.x && px < b.x + b.w && py >= b.y && py < b.y + b.h) {
                    return static_cast<int>(idx);
                }
            }
        }
        return -1;
    }
    const int relX = clientX - m.gridLeft;
    const double relY = contentY - pad;
    if (relX < 0 || relY < 0.0) return -1;

    const int col = relX / m.stepX;
    const int row = static_cast<int>(relY) / m.stepY;
    if (col < 0 || col >= m.cols || row < 0 || row >= m.rows) return -1;

    const int inCellX = relX - col * m.stepX;
    const double inCellY = relY - static_cast<double>(row) * m.stepY;
    if (inCellX >= win_.thumbLayout.cellSize || inCellY >= win_.thumbLayout.cellSize) return -1;

    const size_t idx = static_cast<size_t>(row) * static_cast<size_t>(m.cols) + static_cast<size_t>(col);
    if (idx >= win_.thumbFiles.size()) return -1;
    return static_cast<int>(idx);
}

std::vector<uint8_t> ThumbGridController::renderPlaceholderRgba(
        const int dim, const std::string& label,
        const uint8_t bgR, const uint8_t bgG, const uint8_t bgB,
        const uint8_t borderR, const uint8_t borderG, const uint8_t borderB,
        const uint8_t textR, const uint8_t textG, const uint8_t textB) {
    std::vector<uint8_t> rgba(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 255);
    for (int y = 0; y < dim; y++) {
        for (int x = 0; x < dim; x++) {
            const bool border = (x < 2 || y < 2 || x >= dim - 2 || y >= dim - 2);
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(dim) + static_cast<size_t>(x)) * 4u;
            rgba[o + 0] = border ? borderR : bgR;
            rgba[o + 1] = border ? borderG : bgG;
            rgba[o + 2] = border ? borderB : bgB;
            rgba[o + 3] = 255;
        }
    }
    platform::drawCenteredTextOnRgba(
            rgba.data(), dim, dim,
            16, 16, dim - 16, dim - 16,
            label, std::max(18, dim / 12), false, textR, textG, textB, true);
    return rgba;
}

void ThumbGridController::uploadPlaceholderLayer(const uint32_t layer, const std::vector<uint8_t>& rgba) {
    auto mips = ThumbCache::buildMipChain(
            rgba.data(), ThumbCache::MAX_THUMB_DIM, ThumbCache::MAX_THUMB_DIM, /*opaqueEdgeClamp=*/true);
    const size_t uploadLevels = std::min<size_t>(mips.size(), THUMB_TEXTURE_MIP_LEVELS);
    for (uint8_t level = 0; level < uploadLevels; level++) {
        auto& m = mips[level];
        win_.thumbArrayTexture->setImage(*win_.engine, level,
                0, 0, layer,
                static_cast<uint32_t>(m.width),
                static_cast<uint32_t>(m.height),
                1,
                pixelBufferFromVector(std::move(m.rgba),
                        filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    }
}

void ThumbGridController::ensureResourcesInitialized() {
    if (win_.thumbArrayTexture != nullptr) return;

    win_.thumbArrayTexture = filament::Texture::Builder()
            .width(ThumbCache::MAX_THUMB_DIM)
            .height(ThumbCache::MAX_THUMB_DIM)
            .depth(THUMB_GPU_LAYERS)
            .levels(THUMB_TEXTURE_MIP_LEVELS)
            .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
            .format(filament::Texture::InternalFormat::SRGB8_A8)
            .build(*win_.engine);

    static const std::vector<uint8_t> kLoadingPlaceholder = renderPlaceholderRgba(
            ThumbCache::MAX_THUMB_DIM, "Rendering...",
            28, 31, 37, 46, 51, 61, 168, 178, 194);
    static const std::vector<uint8_t> kFailedPlaceholder = renderPlaceholderRgba(
            ThumbCache::MAX_THUMB_DIM, "Unavailable",
            44, 24, 26, 72, 38, 42, 204, 150, 154);
    uploadPlaceholderLayer(THUMB_LOADING_LAYER, kLoadingPlaceholder);
    uploadPlaceholderLayer(THUMB_FAILED_LAYER, kFailedPlaceholder);

    if (win_.thumbMaterialInstance == nullptr) {
        win_.thumbMaterialInstance = win_.shared->thumbMaterial->createInstance();
        win_.thumbMaterialInstance->setParameter("background", float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
    }
    win_.thumbMaterialInstance->setParameter("thumbs", win_.thumbArrayTexture, thumbArraySampler());
    // Submit the array texture allocation and placeholder uploads immediately instead of batching
    // them with dozens of subsequent thumbnail staging copies.
    win_.engine->flush();

    win_.thumbCache.start();
}

void ThumbGridController::ensureSelectedVisible(const int fbWidth, const int fbHeight) {
    if (win_.thumbFiles.empty()) {
        win_.thumbScrollY = 0.0;
        return;
    }
    const ThumbGridMetrics m = computeMetrics(fbWidth, fbHeight);
    const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;
    win_.thumbScrollY = std::clamp(win_.thumbScrollY, 0.0, m.maxScrollY);

    const size_t selIdx = std::min(win_.thumbSelected, win_.thumbFiles.size() - 1);
    const ThumbTileBox box = m.tileAt(selIdx, win_.thumbLayout.cellSize, pad);
    const double tileTop = static_cast<double>(box.y);
    const double tileBottom = static_cast<double>(box.y + box.h);
    if (tileTop - pad < win_.thumbScrollY) {
        win_.thumbScrollY = std::max(0.0, tileTop - pad);
    } else if (tileBottom + pad > win_.thumbScrollY + m.gridH) {
        win_.thumbScrollY = std::min(m.maxScrollY, tileBottom + pad - m.gridH);
    }
}

bool ThumbGridController::allVisibleReady(const int fbWidth, const int fbHeight) const {
    if (win_.thumbFiles.empty()) return true;
    const ThumbGridMetrics m = computeMetrics(fbWidth, fbHeight);
    const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;
    int firstVisibleRow = 0, lastVisibleRow = -1;
    m.visibleRowRange(win_.thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, win_.thumbFiles.size(), rowStart, rowEnd);
        for (size_t idx = rowStart; idx < rowEnd; idx++) {
            if (win_.thumbFileToSlot.find(idx) == win_.thumbFileToSlot.end() &&
                win_.thumbFailedIndices.find(idx) == win_.thumbFailedIndices.end()) {
                return false;
            }
        }
    }
    return true;
}

void ThumbGridController::preloadVisibleBeforePresent(const int fbWidth, const int fbHeight, const int maxWaitMs) {
    if (win_.thumbFiles.empty() || win_.thumbArrayTexture == nullptr) return;
    scheduleVisible(fbWidth, fbHeight);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxWaitMs);
    while (!allVisibleReady(fbWidth, fbHeight)) {
        bool uploadedBatch = false;
        while (pollAndUploadCompleted()) {
            uploadedBatch = true;
            // Flush each small batch so staging buffers submit & recycle incrementally on the GPU.
            win_.engine->flush();
        }
        if (allVisibleReady(fbWidth, fbHeight)) break;
        if (!win_.thumbCache.hasFastPendingWork()) break;
        if (std::chrono::steady_clock::now() >= deadline) break;
        if (!uploadedBatch) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    while (pollAndUploadCompleted()) {
        win_.engine->flush();
    }
}

void ThumbGridController::scheduleVisible(const int fbWidth, const int fbHeight) {
    if (win_.thumbFiles.empty()) return;
    const ThumbGridMetrics m = computeMetrics(fbWidth, fbHeight);
    const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;
    int firstVisibleRow = 0, lastVisibleRow = -1;
    m.visibleRowRange(win_.thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
    if (lastVisibleRow < firstVisibleRow) return;

    // Skip locking ThumbCache & waking worker threads when a 1px window resize
    // didn't change the visible tile rows, columns, folder generation, or selection.
    if (!win_.thumbQueueDirty &&
        win_.lastScheduledThumbGen == win_.thumbFolderGen &&
        win_.lastScheduledFirstRow == firstVisibleRow &&
        win_.lastScheduledLastRow == lastVisibleRow &&
        win_.lastScheduledCols == m.cols &&
        win_.lastScheduledSelected == win_.thumbSelected) {
        return;
    }
    win_.lastScheduledThumbGen = win_.thumbFolderGen;
    win_.lastScheduledFirstRow = firstVisibleRow;
    win_.lastScheduledLastRow = lastVisibleRow;
    win_.lastScheduledCols = m.cols;
    win_.lastScheduledSelected = win_.thumbSelected;

    // Preload more than a full page ahead and behind so PgDn/PgUp lands on already-uploaded GPU tiles.
    const int lookaheadRows = std::max(4, m.visibleRows + 2);
    const int preFirstRow = std::max(0, firstVisibleRow - lookaheadRows);
    const int preLastRow = std::min(std::max(0, m.rows - 1), lastVisibleRow + lookaheadRows);

    std::vector<size_t> missingVisible;
    std::vector<size_t> missingLookahead;

    const bool wantFullRes = (win_.thumbLayout.cellSize > THUMB_PACKED_CELL_THRESHOLD);
    auto inspectRow = [&](const int row, const uint64_t tick, std::vector<size_t>& outMissing, const bool upgradePacked) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, win_.thumbFiles.size(), rowStart, rowEnd);
        for (size_t idx = rowStart; idx < rowEnd; idx++) {
            if (const auto it = win_.thumbFileToSlot.find(idx); it != win_.thumbFileToSlot.end()) {
                ThumbGpuSlot& gs = win_.thumbGpuSlots[it->second];
                gs.lastUsedTick = tick;
                if (upgradePacked && wantFullRes && gs.packedQuadrant) {
                    outMissing.push_back(idx);
                }
                continue;
            }
            if (win_.thumbFailedIndices.find(idx) != win_.thumbFailedIndices.end()) continue;
            outMissing.push_back(idx);
        }
    };

    // Touch lookahead rows with an earlier tick, then visible rows with the newest tick so LRU
    // eviction always preserves the visible page first, then adjacent pages. Cap lookahead to the
    // remaining GPU slots so preloading never evicts visible thumbnails.
    size_t visibleCount = 0;
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, win_.thumbFiles.size(), rowStart, rowEnd);
        if (rowEnd > rowStart) visibleCount += (rowEnd - rowStart);
    }
    const size_t slotBudget = wantFullRes ? THUMB_DYNAMIC_LAYERS : THUMB_DYNAMIC_SLOTS;
    size_t lookaheadBudget = (slotBudget > visibleCount + 1)
            ? (slotBudget - visibleCount - 1)
            : 0;
    const uint64_t lookaheadTick = ++win_.thumbLruTick;
    auto inspectLookaheadRow = [&](const int row) {
        if (lookaheadBudget == 0) return;
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, win_.thumbFiles.size(), rowStart, rowEnd);
        const size_t rowCount = (rowEnd > rowStart) ? (rowEnd - rowStart) : 0;
        if (rowCount > lookaheadBudget) {
            lookaheadBudget = 0;
            return;
        }
        lookaheadBudget -= rowCount;
        inspectRow(row, lookaheadTick, missingLookahead, /*upgradePacked=*/false);
    };
    for (int dist = 1; dist <= lookaheadRows && lookaheadBudget > 0; dist++) {
        const int belowRow = lastVisibleRow + dist;
        if (belowRow <= preLastRow) {
            inspectLookaheadRow(belowRow);
        }
        const int aboveRow = firstVisibleRow - dist;
        if (aboveRow >= preFirstRow) {
            inspectLookaheadRow(aboveRow);
        }
    }

    const uint64_t visibleTick = ++win_.thumbLruTick;
    // Always prioritize the currently selected thumbnail first if it hasn't finished rendering yet.
    bool selectedQueuedFirst = false;
    if (win_.thumbSelected < win_.thumbFiles.size()) {
        if (const auto it = win_.thumbFileToSlot.find(win_.thumbSelected); it != win_.thumbFileToSlot.end()) {
            ThumbGpuSlot& gs = win_.thumbGpuSlots[it->second];
            gs.lastUsedTick = visibleTick;
            if (wantFullRes && gs.packedQuadrant) {
                missingVisible.push_back(win_.thumbSelected);
                selectedQueuedFirst = true;
            }
        } else if (win_.thumbFailedIndices.find(win_.thumbSelected) == win_.thumbFailedIndices.end()) {
            missingVisible.push_back(win_.thumbSelected);
            selectedQueuedFirst = true;
        }
    }
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        inspectRow(row, visibleTick, missingVisible, /*upgradePacked=*/true);
    }
    if (selectedQueuedFirst && missingVisible.size() > 1) {
        // Remove duplicate of thumbSelected if it also appeared in the visible row scan.
        missingVisible.erase(
                std::remove(missingVisible.begin() + 1, missingVisible.end(), win_.thumbSelected),
                missingVisible.end());
    }

    missingVisible.insert(missingVisible.end(), missingLookahead.begin(), missingLookahead.end());
    win_.thumbCache.setPriorityQueue(win_.thumbFolderGen, missingVisible);
    win_.thumbQueueDirty = false;
}

void ThumbGridController::invalidateFolderThumbForDir(const std::filesystem::path& dirPath) {
    if (dirPath.empty()) return;
    // Invalidate the current folder's cached collage (and up to one parent level for nested
    // folders like Show/Season 1) on disk and in every open window's warm GPU LRU cache,
    // without recursively generating anything.
    std::filesystem::path cur = dirPath;
    for (int depth = 0; depth < 2; depth++) {
        if (cur.empty()) break;
        const std::filesystem::path parent = cur.parent_path();
        if (parent == cur) break;  // Stop at drive / filesystem root.

        ThumbGenerator::invalidateFolderThumbCache(cur);

        const std::string targetKey = utf8FromPath(cur);
        if (win_.shared != nullptr && !targetKey.empty()) {
            for (const auto& win : win_.shared->windows) {
                if (!win) continue;
                bool evictedActive = false;
                for (uint32_t i = 0; i < THUMB_DYNAMIC_SLOTS; i++) {
                    ThumbGpuSlot& gs = win->thumbGpuSlots[i];
                    if (!gs.occupied || gs.pathKey != targetKey) continue;
                    if (gs.folderGeneration == win->thumbFolderGen) {
                        win->thumbFileToSlot.erase(gs.fileIndex);
                        evictedActive = true;
                    }
                    gs.occupied = false;
                    gs.packedQuadrant = false;
                    gs.pathKey.clear();
                    gs.fromMediaArt = false;
                    gs.isMoviePoster = false;
                }
                if (evictedActive) {
                    win->thumbQueueDirty = true;
                    win->thumbGridDirty = true;
                    win->needsRender = true;
                }
            }
        }
        cur = parent;
    }
}

bool ThumbGridController::pollAndUploadCompleted() {
    if (!win_.thumbnailMode || win_.thumbArrayTexture == nullptr) return false;
    std::vector<CompletedThumb> ready;
    ready.reserve(16);
    win_.thumbCache.pollCompleted(ready, 16);

    std::vector<CompletedThumb> readyMedia;
    if (win_.shared != nullptr) {
        const MediaArtMode artMode = win_.useMoviePosters
                ? MediaArtMode::MoviePoster
                : MediaArtMode::LandscapeCard;
        readyMedia.reserve(8);
        win_.shared->mediaArt.pollCompleted(win_.windowId, win_.thumbFolderGen, artMode, readyMedia, 8);
    }
    if (ready.empty() && readyMedia.empty()) return false;

    bool changed = false;
    auto uploadOne = [&](CompletedThumb& done, const bool isMediaArtUpgrade) {
        if (done.folderGeneration != win_.thumbFolderGen) return;
        if (done.failed || done.mips.empty() ||
            done.width <= 0 || done.height <= 0 ||
            done.width > ThumbCache::MAX_THUMB_DIM || done.height > ThumbCache::MAX_THUMB_DIM) {
            if (!isMediaArtUpgrade) {
                win_.thumbFailedIndices.insert(done.fileIndex);
                changed = true;
            }
            return;
        }

        if (!done.mediaTitle.empty() && done.fileIndex < win_.thumbMediaOverlays.size()) {
            const std::string cleanTitle = media_art::cleanServiceTitleForDisplay(done.mediaTitle);
            if (!cleanTitle.empty()) {
                std::string cacheKey;
                if (win_.thumbMediaOverlays[done.fileIndex].has_value()) {
                    cacheKey = win_.thumbMediaOverlays[done.fileIndex]->cacheKey;
                } else if (done.fileIndex < win_.thumbFiles.size() && !win_.isThumbDirectory(done.fileIndex)) {
                    const media_art::ParsedMediaQuery q = media_art::parseMediaTitle(win_.thumbFiles[done.fileIndex], false);
                    if (q.valid() && (q.kind == media_art::MediaQueryKind::Movie ||
                                      q.kind == media_art::MediaQueryKind::TvEpisode)) {
                        media_art::MediaOverlayInfo info;
                        info.kind = q.kind;
                        info.title = cleanTitle;
                        info.cacheKey = q.cacheKey;
                        info.year = q.year;
                        info.season = q.season;
                        info.episode = q.episode;
                        cacheKey = info.cacheKey;
                        win_.thumbMediaOverlays[done.fileIndex] = std::move(info);
                        changed = true;
                    }
                }
                if (!cacheKey.empty()) {
                    if (win_.shared != nullptr) {
                        win_.shared->cacheMediaTitle(cacheKey, cleanTitle);
                    }
                    for (auto& ov : win_.thumbMediaOverlays) {
                        if (ov.has_value() && ov->cacheKey == cacheKey && ov->title != cleanTitle) {
                            ov->title = cleanTitle;
                            changed = true;
                        }
                    }
                }
            }
        }

        const bool wantPacked = (win_.thumbLayout.cellSize <= THUMB_PACKED_CELL_THRESHOLD) &&
                (done.mips.size() > THUMB_TEXTURE_MIP_LEVELS);
        bool usePacked = wantPacked;
        uint32_t slotIdx = 0;
        uint32_t oldSlotToRelease = UINT32_MAX;

        auto clearSlot = [&](const uint32_t idx) {
            ThumbGpuSlot& s = win_.thumbGpuSlots[idx];
            if (s.occupied && s.folderGeneration == win_.thumbFolderGen) {
                const auto mapIt = win_.thumbFileToSlot.find(s.fileIndex);
                if (mapIt != win_.thumbFileToSlot.end() && mapIt->second == idx) {
                    win_.thumbFileToSlot.erase(mapIt);
                }
            }
            s.occupied = false;
            s.packedQuadrant = false;
            s.fromMediaArt = false;
            s.isMoviePoster = false;
            s.fileStamp = {};
            s.pathKey.clear();
        };
        auto layerIsFullMode = [&](const uint32_t layer) {
            const ThumbGpuSlot& s0 = win_.thumbGpuSlots[ThumbGpuSlot::slotOf(layer, 0)];
            return s0.occupied && !s0.packedQuadrant;
        };
        auto layerIsEmpty = [&](const uint32_t layer) {
            for (uint32_t q = 0; q < THUMB_QUADRANTS_PER_LAYER; q++) {
                if (win_.thumbGpuSlots[ThumbGpuSlot::slotOf(layer, q)].occupied) return false;
            }
            return true;
        };

        bool reuseExistingSlot = false;
        if (const auto existing = win_.thumbFileToSlot.find(done.fileIndex); existing != win_.thumbFileToSlot.end()) {
            const uint32_t curIdx = existing->second;
            const ThumbGpuSlot& cur = win_.thumbGpuSlots[curIdx];
            if (cur.occupied && cur.folderGeneration == win_.thumbFolderGen) {
                const bool upgradingPackedToFull = (!wantPacked && cur.packedQuadrant);
                if (cur.fromMediaArt && !upgradingPackedToFull) {
                    // Never overwrite existing media art with a late raw video frame or redundant upload.
                    if (!done.fromMediaArt || isMediaArtUpgrade) {
                        return;
                    }
                }
                if (cur.packedQuadrant == wantPacked) {
                    slotIdx = curIdx;
                    usePacked = cur.packedQuadrant;
                    reuseExistingSlot = true;
                } else if (upgradingPackedToFull) {
                    // Allocate a full 512px layer, then release the old 256px quadrant.
                    oldSlotToRelease = curIdx;
                } else {
                    // Keep the existing higher-res full layer in place.
                    slotIdx = curIdx;
                    usePacked = false;
                    reuseExistingSlot = true;
                }
            }
        }

        if (!reuseExistingSlot) {
            if (wantPacked) {
                bool foundFree = false;
                // 1. Prefer a free quadrant inside an already-packed layer (maximizes layer packing).
                for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS && !foundFree; layer++) {
                    if (layerIsFullMode(layer) || layerIsEmpty(layer)) continue;
                    for (uint32_t q = 0; q < THUMB_QUADRANTS_PER_LAYER; q++) {
                        const uint32_t cand = ThumbGpuSlot::slotOf(layer, q);
                        if (!win_.thumbGpuSlots[cand].occupied) {
                            slotIdx = cand;
                            foundFree = true;
                            break;
                        }
                    }
                }
                // 2. Otherwise claim quadrant 0 of a completely empty layer.
                if (!foundFree) {
                    for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS; layer++) {
                        if (layerIsEmpty(layer)) {
                            slotIdx = ThumbGpuSlot::slotOf(layer, 0);
                            foundFree = true;
                            break;
                        }
                    }
                }
                // 3. Otherwise evict the oldest inactive slot (or oldest active slot).
                if (!foundFree) {
                    uint64_t oldestInactiveTick = UINT64_MAX;
                    uint32_t oldestInactiveSlot = 0;
                    bool hasInactive = false;
                    uint64_t oldestActiveTick = UINT64_MAX;
                    uint32_t oldestActiveSlot = 0;
                    for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS; layer++) {
                        const uint32_t qCount = layerIsFullMode(layer) ? 1u : THUMB_QUADRANTS_PER_LAYER;
                        for (uint32_t q = 0; q < qCount; q++) {
                            const uint32_t cand = ThumbGpuSlot::slotOf(layer, q);
                            const ThumbGpuSlot& gs = win_.thumbGpuSlots[cand];
                            if (!gs.occupied) continue;
                            if (gs.folderGeneration != win_.thumbFolderGen) {
                                if (gs.lastUsedTick < oldestInactiveTick) {
                                    oldestInactiveTick = gs.lastUsedTick;
                                    oldestInactiveSlot = cand;
                                    hasInactive = true;
                                }
                            } else if (gs.lastUsedTick < oldestActiveTick) {
                                oldestActiveTick = gs.lastUsedTick;
                                oldestActiveSlot = cand;
                            }
                        }
                    }
                    if (isMediaArtUpgrade && !hasInactive) {
                        return;
                    }
                    slotIdx = hasInactive ? oldestInactiveSlot : oldestActiveSlot;
                    clearSlot(slotIdx);
                }
            } else {
                // Full 512x512 layer allocation (used when cellSize > 256).
                bool foundFree = false;
                for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS; layer++) {
                    if (layerIsEmpty(layer)) {
                        slotIdx = ThumbGpuSlot::slotOf(layer, 0);
                        foundFree = true;
                        break;
                    }
                }
                if (!foundFree) {
                    uint64_t oldestInactiveLayerTick = UINT64_MAX;
                    uint32_t oldestInactiveLayer = 0;
                    bool hasInactiveLayer = false;
                    uint64_t oldestActiveLayerTick = UINT64_MAX;
                    uint32_t oldestActiveLayer = 0;
                    for (uint32_t layer = 0; layer < THUMB_DYNAMIC_LAYERS; layer++) {
                        bool layerHasActive = false;
                        uint64_t newestInLayer = 0;
                        for (uint32_t q = 0; q < THUMB_QUADRANTS_PER_LAYER; q++) {
                            const ThumbGpuSlot& gs = win_.thumbGpuSlots[ThumbGpuSlot::slotOf(layer, q)];
                            if (!gs.occupied) continue;
                            if (gs.folderGeneration == win_.thumbFolderGen) layerHasActive = true;
                            newestInLayer = std::max(newestInLayer, gs.lastUsedTick);
                        }
                        if (!layerHasActive) {
                            if (newestInLayer < oldestInactiveLayerTick) {
                                oldestInactiveLayerTick = newestInLayer;
                                oldestInactiveLayer = layer;
                                hasInactiveLayer = true;
                            }
                        } else if (newestInLayer < oldestActiveLayerTick) {
                            oldestActiveLayerTick = newestInLayer;
                            oldestActiveLayer = layer;
                        }
                    }
                    if (isMediaArtUpgrade && !hasInactiveLayer) {
                        return;
                    }
                    const uint32_t evictLayer = hasInactiveLayer ? oldestInactiveLayer : oldestActiveLayer;
                    for (uint32_t q = 0; q < THUMB_QUADRANTS_PER_LAYER; q++) {
                        clearSlot(ThumbGpuSlot::slotOf(evictLayer, q));
                    }
                    slotIdx = ThumbGpuSlot::slotOf(evictLayer, 0);
                }
            }
        }

        if (oldSlotToRelease != UINT32_MAX && oldSlotToRelease != slotIdx) {
            clearSlot(oldSlotToRelease);
        }

        win_.thumbLruTick++;
        ThumbGpuSlot& gpuSlot = win_.thumbGpuSlots[slotIdx];
        gpuSlot.occupied = true;
        gpuSlot.packedQuadrant = usePacked;
        gpuSlot.folderGeneration = win_.thumbFolderGen;
        gpuSlot.fileIndex = done.fileIndex;
        gpuSlot.pathKey = (done.fileIndex < win_.thumbFiles.size()) ? utf8FromPath(win_.thumbFiles[done.fileIndex]) : std::string{};
        gpuSlot.width = done.width;
        gpuSlot.height = done.height;
        gpuSlot.bottomIsLight = done.bottomIsLight;
        gpuSlot.isFullFrameThumb = done.isFullFrameThumb;
        gpuSlot.fromMediaArt = done.fromMediaArt || isMediaArtUpgrade;
        gpuSlot.isMoviePoster = done.isMoviePoster;
        gpuSlot.fileStamp = (done.fileIndex < win_.thumbFiles.size() && !win_.isThumbDirectory(done.fileIndex))
                ? file_utils::readFileStamp(win_.thumbFiles[done.fileIndex])
                : file_utils::FileStamp{};
        gpuSlot.lastUsedTick = win_.thumbLruTick;
        win_.thumbFileToSlot[done.fileIndex] = slotIdx;
        win_.thumbFailedIndices.erase(done.fileIndex);

        if (done.colorMask != 0 && win_.shared != nullptr && !gpuSlot.pathKey.empty()) {
            win_.shared->cacheColorMask(gpuSlot.pathKey, done.colorMask);
        }
        if (done.isFullFrameThumb && done.width > 0 && done.height > 0) {
            const float ar = std::clamp(
                    static_cast<float>(done.width) / static_cast<float>(done.height), 0.45f, 2.8f);
            if (win_.shared != nullptr && !gpuSlot.pathKey.empty()) {
                win_.shared->cacheAspectRatio(gpuSlot.pathKey, ar);
            }
            if (done.fileIndex < win_.thumbAspectRatios.size() &&
                std::abs(win_.thumbAspectRatios[done.fileIndex] - ar) > 0.02f) {
                win_.thumbAspectRatios[done.fileIndex] = ar;
                win_.thumbAspectGen++;
                win_.cachedGalleryValid = false;
            }
        }

        const uint32_t gpuLayer = ThumbGpuSlot::layerOf(slotIdx);
        const uint32_t quad = ThumbGpuSlot::quadOf(slotIdx);
        const uint32_t baseOffX = usePacked ? static_cast<uint32_t>(ThumbGpuSlot::quadOriginX(quad)) : 0u;
        const uint32_t baseOffY = usePacked ? static_cast<uint32_t>(ThumbGpuSlot::quadOriginY(quad)) : 0u;
        const uint8_t srcMipOffset = usePacked ? 1u : 0u;
        for (uint8_t level = 0; level < THUMB_TEXTURE_MIP_LEVELS; level++) {
            const size_t srcIdx = static_cast<size_t>(level) + srcMipOffset;
            if (srcIdx >= done.mips.size()) break;
            ThumbMipLevel& m = done.mips[srcIdx];
            if (m.width <= 0 || m.height <= 0 || m.rgba.empty()) continue;
            win_.thumbArrayTexture->setImage(*win_.engine, level,
                    baseOffX >> level, baseOffY >> level, gpuLayer,
                    static_cast<uint32_t>(m.width), static_cast<uint32_t>(m.height), 1,
                    pixelBufferFromVector(std::move(m.rgba),
                            filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
        }
        if ((done.freshlyGenerated || isMediaArtUpgrade) &&
            win_.folderThumbInvalidatedGen != win_.thumbFolderGen) {
            win_.folderThumbInvalidatedGen = win_.thumbFolderGen;
            invalidateFolderThumbForDir(win_.activeFolderPath());
        }
        changed = true;
    };

    for (CompletedThumb& done : ready) {
        uploadOne(done, false);
    }
    for (CompletedThumb& done : readyMedia) {
        uploadOne(done, true);
    }
    return changed;
}

void ThumbGridController::stopVideoPreview() {
    if (win_.shared != nullptr) {
        win_.shared->flushAudioHoverVolumeIfDue(/*force=*/true);
    }
    if (win_.hoverPreview.stop()) {
        win_.thumbGridDirty = true;
        win_.needsRender = true;
    }
}

void ThumbGridController::updateVideoHoverTarget(const int hitIndex) {
    win_.hoverPreview.updateTarget(win_, hitIndex);
}

void ThumbGridController::tickVideoPreview() {
    win_.hoverPreview.tick(win_);
}

void ThumbGridController::scrollToThumbTop(const float desiredThumbY0) {
    const UiRect& tr = win_.explorerRegions.gridScrollbarTrack;
    const UiRect& th = win_.explorerRegions.gridScrollbarThumb;
    if (!tr.valid() || !th.valid() || win_.explorerState.gridMaxScrollY <= 0.0) return;
    const float travel = std::max(1.0f, tr.height() - th.height());
    const double frac = std::clamp(static_cast<double>(desiredThumbY0 - tr.y0) / static_cast<double>(travel), 0.0, 1.0);
    const double next = frac * win_.explorerState.gridMaxScrollY;
    if (std::abs(next - win_.thumbScrollY) > 0.1) {
        win_.thumbScrollY = next;
        win_.thumbQueueDirty = true;
        win_.thumbGridDirty = true;
        win_.uiDirty = true;
        win_.needsRender = true;
    }
}

void ThumbGridController::rebuildMesh(const int fbWidth, const int fbHeight) {
    if (win_.thumbArrayTexture == nullptr) return;
    const ThumbGridMetrics m = computeMetrics(fbWidth, fbHeight);
    win_.thumbScrollY = std::clamp(win_.thumbScrollY, 0.0, m.maxScrollY);
    win_.currentVisibleCaptions.clear();
    win_.currentVisibleTvOverlays.clear();
    win_.currentSelectedTiles.clear();

    std::vector<ThumbVertex> vertices;
    std::vector<uint32_t> indices;

    const float clipX0 = static_cast<float>(m.gridX);
    const float clipY0 = static_cast<float>(m.gridY);
    const float clipX1 = static_cast<float>(m.gridX + m.gridW);
    const float clipY1 = static_cast<float>(m.gridY + m.gridH);

    const auto appendQuad = [&](
            float x0, float y0, float x1, float y1,
            const float r, const float g, const float b,
            float u0, float v0, float u1, float v1,
            const float layer, const float textured, const bool clipToGrid = true) {
        if (x1 <= x0 || y1 <= y0) return;
        if (clipToGrid) {
            if (x1 <= clipX0 || x0 >= clipX1 || y1 <= clipY0 || y0 >= clipY1) return;
            const float w = x1 - x0;
            const float h = y1 - y0;
            if (x0 < clipX0) { u0 += (clipX0 - x0) / w * (u1 - u0); x0 = clipX0; }
            if (x1 > clipX1) { u1 -= (x1 - clipX1) / w * (u1 - u0); x1 = clipX1; }
            if (y0 < clipY0) { v0 += (clipY0 - y0) / h * (v1 - v0); y0 = clipY0; }
            if (y1 > clipY1) { v1 -= (y1 - clipY1) / h * (v1 - v0); y1 = clipY1; }
            if (x1 <= x0 || y1 <= y0) return;
        }
        const float ndcX0 = (x0 / static_cast<float>(m.fbWidth)) * 2.0f - 1.0f;
        const float ndcX1 = (x1 / static_cast<float>(m.fbWidth)) * 2.0f - 1.0f;
        const float ndcY0 = 1.0f - (y0 / static_cast<float>(m.fbHeight)) * 2.0f;
        const float ndcY1 = 1.0f - (y1 / static_cast<float>(m.fbHeight)) * 2.0f;

        const auto base = static_cast<uint32_t>(vertices.size());
        vertices.push_back({ndcX0, ndcY0, 0.0f, r, g, b, 1.0f, u0, v0, layer, textured});
        vertices.push_back({ndcX1, ndcY0, 0.0f, r, g, b, 1.0f, u1, v0, layer, textured});
        vertices.push_back({ndcX1, ndcY1, 0.0f, r, g, b, 1.0f, u1, v1, layer, textured});
        vertices.push_back({ndcX0, ndcY1, 0.0f, r, g, b, 1.0f, u0, v1, layer, textured});
        indices.push_back(base + 0);
        indices.push_back(base + 1);
        indices.push_back(base + 2);
        indices.push_back(base + 0);
        indices.push_back(base + 2);
        indices.push_back(base + 3);
    };

    // Theme-matched content backdrop across the grid pane.
    const float bgR = win_.explorerTheme.contentBg.rf();
    const float bgG = win_.explorerTheme.contentBg.gf();
    const float bgB = win_.explorerTheme.contentBg.bf();
    appendQuad(0.0f, 0.0f, static_cast<float>(m.fbWidth), static_cast<float>(m.fbHeight),
            bgR, bgG, bgB, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, false);

    std::vector<UiRect>& selectedRects = win_.currentSelectedTiles;
    UiRect focusRect;  // Only set when the focused item is not selected.
    const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;

    if (!win_.thumbFiles.empty()) {
        int firstRow = 0, lastRow = -1;
        m.visibleRowRange(win_.thumbScrollY, pad, firstRow, lastRow);

        const float invAtlas = 1.0f / static_cast<float>(ThumbCache::MAX_THUMB_DIM);

        for (int row = firstRow; row <= lastRow; row++) {
            size_t rowStart = 0, rowEnd = 0;
            m.rowRange(row, win_.thumbFiles.size(), rowStart, rowEnd);

            for (size_t idx = rowStart; idx < rowEnd; idx++) {
                const ThumbTileBox box = m.tileAt(idx, win_.thumbLayout.cellSize, pad);
                const float cellX = box.x;
                const float cellY = static_cast<float>(m.gridY) + box.y - static_cast<float>(win_.thumbScrollY);
                const float cellW = box.w;
                const float cellH = box.h;

                const UiRect cellRect{cellX, cellY, cellX + cellW, cellY + cellH};
                if (win_.thumbSelection.contains(win_.thumbFiles[idx])) {
                    selectedRects.push_back(cellRect);
                } else if (idx == win_.thumbSelected) {
                    focusRect = cellRect;
                }

                const bool failed = win_.thumbFailedIndices.find(idx) != win_.thumbFailedIndices.end();
                const auto slotIt = win_.thumbFileToSlot.find(idx);
                const bool loaded = (slotIt != win_.thumbFileToSlot.end());
                const bool useVideoPreview = win_.hoverPreview.hasFrameFor(idx);
                const bool isNonImage = win_.isThumbDirectory(idx) || !FolderIndex::isSupportedImageExtension(win_.thumbFiles[idx]);
                bool bottomLight = !win_.explorerTheme.darkMode;

                if (!loaded && !useVideoPreview) {
                    const float phLayer = static_cast<float>(failed ? THUMB_FAILED_LAYER : THUMB_LOADING_LAYER);
                    const float drawS = std::min(cellW, cellH);
                    const float drawX = cellX + (cellW - drawS) * 0.5f;
                    const float drawY = cellY + (cellH - drawS) * 0.5f;
                    const float u0 = 0.5f * invAtlas;
                    const float v0 = 0.5f * invAtlas;
                    const float u1 = (static_cast<float>(ThumbCache::MAX_THUMB_DIM) - 0.5f) * invAtlas;
                    const float v1 = u1;
                    appendQuad(
                            drawX, drawY, drawX + drawS, drawY + drawS,
                            1.0f, 1.0f, 1.0f,
                            u0, v0, u1, v1,
                            phLayer, 1.0f);
                    bottomLight = !win_.explorerTheme.darkMode;
                }

                if (loaded || useVideoPreview) {
                    const uint32_t slotIdx = useVideoPreview ? 0u : slotIt->second;
                    const uint32_t gpuLayer = useVideoPreview
                            ? THUMB_VIDEO_PREVIEW_LAYER
                            : ThumbGpuSlot::layerOf(slotIdx);
                    const bool isPacked = !useVideoPreview && win_.thumbGpuSlots[slotIdx].packedQuadrant;
                    const float originX = isPacked
                            ? static_cast<float>(ThumbGpuSlot::quadOriginX(ThumbGpuSlot::quadOf(slotIdx)))
                            : 0.0f;
                    const float originY = isPacked
                            ? static_cast<float>(ThumbGpuSlot::quadOriginY(ThumbGpuSlot::quadOf(slotIdx)))
                            : 0.0f;
                    const int srcW = useVideoPreview ? win_.hoverPreview.frameWidth() : win_.thumbGpuSlots[slotIdx].width;
                    const int srcH = useVideoPreview ? win_.hoverPreview.frameHeight() : win_.thumbGpuSlots[slotIdx].height;
                    const bool isSlotFullFrame = useVideoPreview ? !win_.hoverPreview.isAudio() : win_.thumbGpuSlots[slotIdx].isFullFrameThumb;
                    const bool slotBottomIsLight = loaded ? win_.thumbGpuSlots[slotIt->second].bottomIsLight : false;
                    bottomLight = !win_.explorerTheme.darkMode;
                    if (srcW > 0 && srcH > 0) {
                        const float texW = isPacked ? (static_cast<float>(srcW) * 0.5f) : static_cast<float>(srcW);
                        const float texH = isPacked ? (static_cast<float>(srcH) * 0.5f) : static_cast<float>(srcH);
                        const float uvInset = isPacked ? 1.5f : 0.5f;
                        const float minU = std::min(uvInset, texW * 0.5f);
                        const float minV = std::min(uvInset, texH * 0.5f);
                        const float maxU = std::max(minU, texW - uvInset);
                        const float maxV = std::max(minV, texH - uvInset);
                        float drawX = 0.0f;
                        float drawY = 0.0f;
                        float drawW = 0.0f;
                        float drawH = 0.0f;
                        float u0 = 0.0f;
                        float v0 = 0.0f;
                        float u1 = 0.0f;
                        float v1 = 0.0f;

                        // In Justified Gallery mode, full-frame images, videos, & folder collages match their
                        // tile's exact bounds edge-to-edge. In Uniform Grid mode, cover-crop cleanly to square.
                        const bool isDirTile = win_.isThumbDirectory(idx);
                        const bool isFullFrameMedia = (!isNonImage || isSlotFullFrame || isDirTile);
                        if (m.galleryMode && isFullFrameMedia) {
                            drawW = cellW;
                            drawH = cellH;
                            drawX = cellX;
                            drawY = cellY;
                            // Center-crop minimally if tile aspect differs slightly (e.g. clamped panorama).
                            const float tileAr = cellW / std::max(1.0f, cellH);
                            const float texAr = texW / std::max(1.0f, texH);
                            float cropW = texW;
                            float cropH = texH;
                            if (texAr > tileAr * 1.01f) {
                                cropW = texH * tileAr;
                            } else if (texAr < tileAr * 0.99f) {
                                cropH = texW / tileAr;
                            }
                            const float cropX0 = (texW - cropW) * 0.5f;
                            const float cropY0 = (texH - cropH) * 0.5f;
                            u0 = (originX + std::clamp(cropX0, minU, maxU)) * invAtlas;
                            v0 = (originY + std::clamp(cropY0, minV, maxV)) * invAtlas;
                            u1 = (originX + std::clamp(cropX0 + cropW, minU, maxU)) * invAtlas;
                            v1 = (originY + std::clamp(cropY0 + cropH, minV, maxV)) * invAtlas;
                        } else if (isFullFrameMedia) {
                            drawW = cellW;
                            drawH = cellH;
                            drawX = cellX;
                            drawY = cellY;

                            const float side = std::min(texW, texH);
                            const float cropX0 = (texW - side) * 0.5f;
                            const float cropY0 = (texH - side) * 0.5f;
                            u0 = (originX + std::clamp(cropX0, minU, maxU)) * invAtlas;
                            v0 = (originY + std::clamp(cropY0, minV, maxV)) * invAtlas;
                            u1 = (originX + std::clamp(cropX0 + side, minU, maxU)) * invAtlas;
                            v1 = (originY + std::clamp(cropY0 + side, minV, maxV)) * invAtlas;
                        } else {
                            const bool isAudioTile =
                                    !isDirTile && isSupportedAudioExtension(win_.thumbFiles[idx]);
                            const bool fillTile = isSlotFullFrame || isAudioTile;
                            const float iconScale = fillTile ? 1.0f : 0.72f;
                            const float boxMaxW = cellW * iconScale;
                            const float boxMaxH = cellH * iconScale;
                            const double scale = std::min(
                                    static_cast<double>(boxMaxW) / static_cast<double>(srcW),
                                    static_cast<double>(boxMaxH) / static_cast<double>(srcH));
                            drawW = static_cast<float>(srcW * scale);
                            drawH = static_cast<float>(srcH * scale);
                            drawX = cellX + (cellW - drawW) * 0.5f;
                            drawY = cellY + (cellH - drawH) * 0.5f - (!fillTile ? 6.0f : 0.0f);
                            u0 = (originX + minU) * invAtlas;
                            v0 = (originY + minV) * invAtlas;
                            u1 = (originX + maxU) * invAtlas;
                            v1 = (originY + maxV) * invAtlas;
                        }

                        // Only flip caption text contrast based on thumbnail brightness when the
                        // drawn graphic actually reaches behind the bottom caption strip.
                        const float captionTopY = cellY + cellH - 24.0f;
                        if (isFullFrameMedia || (drawY + drawH) > captionTopY) {
                            bottomLight = slotBottomIsLight;
                        }

                        appendQuad(
                                drawX, drawY, drawX + drawW, drawY + drawH,
                                1.0f, 1.0f, 1.0f,
                                u0, v0, u1, v1,
                                static_cast<float>(gpuLayer), 1.0f);
                    }
                }

                if (win_.thumbCaptionsVisible) {
                    win_.currentVisibleCaptions.push_back({
                        cellX,
                        cellY,
                        cellX + cellW,
                        cellY + cellH,
                        win_.nav.cachedThumbFilenameUtf8(idx),
                        bottomLight
                    });
                }

                if (idx < win_.thumbMediaOverlays.size() && win_.thumbMediaOverlays[idx].has_value() && !useVideoPreview) {
                    const bool isSlotMoviePoster = loaded && win_.thumbGpuSlots[slotIt->second].isMoviePoster;
                    const bool isSlotMediaArt = loaded && win_.thumbGpuSlots[slotIt->second].fromMediaArt;
                    const media_art::MediaOverlayInfo& mediaOv = *win_.thumbMediaOverlays[idx];
                    const bool isNonWidePersonalClip =
                            (mediaOv.kind == media_art::MediaQueryKind::Movie) &&
                            loaded && !isSlotMediaArt &&
                            win_.thumbGpuSlots[slotIt->second].width > 0 &&
                            win_.thumbGpuSlots[slotIt->second].height > 0 &&
                            (static_cast<float>(win_.thumbGpuSlots[slotIt->second].width) /
                             static_cast<float>(win_.thumbGpuSlots[slotIt->second].height)) < 1.25f;
                    if (!isSlotMoviePoster && !isNonWidePersonalClip && (!win_.useMoviePosters || loaded)) {
                        std::string subLong;
                        std::string subShort;
                        if (mediaOv.kind == media_art::MediaQueryKind::TvEpisode) {
                            if (mediaOv.season.has_value() && mediaOv.episode.has_value()) {
                                char shortBuf[32];
                                std::snprintf(shortBuf, sizeof(shortBuf), "S%02d \xC2\xB7 E%02d",
                                        *mediaOv.season, *mediaOv.episode);
                                subLong = "Season " + std::to_string(*mediaOv.season) +
                                        " \xC2\xB7 Episode " + std::to_string(*mediaOv.episode);
                                subShort = shortBuf;
                            } else if (mediaOv.season.has_value()) {
                                char shortBuf[24];
                                std::snprintf(shortBuf, sizeof(shortBuf), "S%02d", *mediaOv.season);
                                subLong = "Season " + std::to_string(*mediaOv.season);
                                subShort = shortBuf;
                            }
                        } else if (mediaOv.kind == media_art::MediaQueryKind::Movie && mediaOv.year.has_value()) {
                            subLong = std::to_string(*mediaOv.year);
                            subShort = subLong;
                        }
                        ExplorerTileTvOverlay tvOv;
                        tvOv.x0 = cellX;
                        tvOv.y0 = cellY;
                        tvOv.x1 = cellX + cellW;
                        tvOv.y1 = cellY + cellH;
                        tvOv.title = mediaOv.title;
                        tvOv.subtitleLong = std::move(subLong);
                        tvOv.subtitleShort = std::move(subShort);
                        tvOv.hasCornerPoster = isSlotMediaArt;
                        tvOv.isSelectedMulti = (win_.thumbSelection.size() > 1 && win_.thumbSelection.contains(win_.thumbFiles[idx]));
                        tvOv.isStarred = (!win_.isThumbDirectory(idx) && win_.favorites.contains(win_.thumbFiles[idx]));
                        win_.currentVisibleTvOverlays.push_back(std::move(tvOv));
                    }
                }
            }
        }
    }

    // Outlines: the Windows accent color around selected items, and a thin gray one around the focused item
    // when it is not selected. They get thicker when several items are selected.
    const auto appendOutline = [&](const UiRect& r, const float b, const ThemeColor c) {
        appendQuad(r.x0 - b, r.y0 - b, r.x1 + b, r.y0, c.rf(), c.gf(), c.bf(), 0, 0, 0, 0, 0, 0);
        appendQuad(r.x0 - b, r.y1, r.x1 + b, r.y1 + b, c.rf(), c.gf(), c.bf(), 0, 0, 0, 0, 0, 0);
        appendQuad(r.x0 - b, r.y0, r.x0, r.y1, c.rf(), c.gf(), c.bf(), 0, 0, 0, 0, 0, 0);
        appendQuad(r.x1, r.y0, r.x1 + b, r.y1, c.rf(), c.gf(), c.bf(), 0, 0, 0, 0, 0, 0);
    };
    if (win_.thumbLayout.thumbBorder > 0) {
        const float b = std::max(static_cast<float>(win_.thumbLayout.thumbBorder),
                (win_.thumbSelection.size() > 1) ? 3.0f : (win_.explorerChromeVisible ? 2.0f : 1.0f));
        for (const UiRect& r : selectedRects) appendOutline(r, b, win_.explorerTheme.accent);
        if (focusRect.valid()) appendOutline(focusRect, 1.0f, win_.explorerTheme.textSecondary);
    }

    // Main grid scrollbar is rendered in buildExplorerUiMesh() with slim Win11 Fluent styling & arrows.

    win_.thumbGridMesh.upload(win_.engine, win_.scene, win_.thumbMaterialInstance,
            std::move(vertices), std::move(indices),
            configureThumbVertex,
            /*priority=*/4, /*cull=*/false,
            /*minVertexCapacity=*/4096, /*minIndexCapacity=*/6144,
            DynamicRenderableMesh<ThumbVertex, uint32_t>::defaultUnitBounds(),
            /*addToScene=*/win_.thumbnailMode);

    win_.thumbGridDirty = false;
    win_.starDirty = true;
    win_.uiDirty = true;
}

std::filesystem::path ThumbGridController::focusedPath() const {
    return win_.thumbSelected < win_.thumbFiles.size() ? win_.thumbFiles[win_.thumbSelected] : std::filesystem::path{};
}

std::optional<size_t> ThumbGridController::activeIndex() const {
    if (win_.thumbSelection.empty()) return std::nullopt;
    if (win_.thumbSelected < win_.thumbFiles.size() && win_.thumbSelection.contains(win_.thumbFiles[win_.thumbSelected])) return win_.thumbSelected;
    for (size_t i = 0; i < win_.thumbFiles.size(); i++) {
        if (win_.thumbSelection.contains(win_.thumbFiles[i])) return i;
    }
    return std::nullopt;
}

void ThumbGridController::selectAll() {
    win_.thumbSelection.selectAll(win_.thumbFiles);
    win_.thumbGridDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void ThumbGridController::clearSelection() {
    if (win_.thumbSelection.empty()) return;
    win_.thumbSelection.clear();
    win_.thumbGridDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void ThumbGridController::selectIndex(const size_t newIndex, const bool scrollToShow, const SelectMode mode) {
    if (win_.thumbFiles.empty()) return;
    win_.thumbSelected = std::min(newIndex, win_.thumbFiles.size() - 1);
    switch (mode) {
        case SelectMode::Only: win_.thumbSelection.selectOnly(win_.thumbFiles[win_.thumbSelected]); break;
        case SelectMode::Toggle: win_.thumbSelection.toggle(win_.thumbFiles[win_.thumbSelected]); break;
        case SelectMode::Range: win_.thumbSelection.selectRange(win_.thumbFiles, win_.thumbSelected, false); break;
        case SelectMode::AddRange: win_.thumbSelection.selectRange(win_.thumbFiles, win_.thumbSelected, true); break;
        case SelectMode::FocusOnly: break;
    }
    if (win_.windowHost.isMetadataWindowOpen()) {
        win_.refreshMetadataWindow();
    }
    if (scrollToShow) {
        ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
        win_.thumbQueueDirty = true;
    } else if (win_.isSelectedThumbRendering()) {
        // Bump newly selected unrendered tile to the front of the worker queue immediately.
        win_.thumbQueueDirty = true;
    }
    win_.thumbGridDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void ThumbGridController::handleNavigation() {
    const SelectMode selectMode = std::exchange(win_.pendingThumbExtend, false) ? SelectMode::Range : SelectMode::Only;
    if (!win_.thumbnailMode) {
        win_.pendingThumbMoveX = 0;
        win_.pendingThumbMoveY = 0;
        win_.pendingThumbPage = 0;
        win_.pendingThumbHome = false;
        win_.pendingThumbEnd = false;
        win_.pendingThumbScrollDelta = 0.0;
        return;
    }
    const int fbW = win_.active().viewportWidth;
    const int fbH = win_.active().viewportHeight;
    const ThumbGridMetrics m = computeMetrics(fbW, fbH);

    if (const double scrollDelta = std::exchange(win_.pendingThumbScrollDelta, 0.0); scrollDelta != 0.0) {
        const double nextScroll = std::clamp(win_.thumbScrollY + scrollDelta, 0.0, m.maxScrollY);
        if (nextScroll != win_.thumbScrollY) {
            win_.thumbScrollY = nextScroll;
            win_.thumbQueueDirty = true;
            win_.thumbGridDirty = true;
            win_.needsRender = true;
        }
    }

    if (win_.thumbFiles.empty()) {
        win_.pendingThumbMoveX = 0;
        win_.pendingThumbMoveY = 0;
        win_.pendingThumbPage = 0;
        win_.pendingThumbHome = false;
        win_.pendingThumbEnd = false;
        return;
    }

    ptrdiff_t idx = static_cast<ptrdiff_t>(win_.thumbSelected);
    const ptrdiff_t maxIdx = static_cast<ptrdiff_t>(win_.thumbFiles.size()) - 1;
    bool moved = false;

    if (std::exchange(win_.pendingThumbHome, false)) {
        idx = 0;
        moved = true;
    }
    if (std::exchange(win_.pendingThumbEnd, false)) {
        idx = maxIdx;
        moved = true;
    }
    if (const int dx = std::exchange(win_.pendingThumbMoveX, 0); dx != 0) {
        idx = std::clamp<ptrdiff_t>(idx + dx, 0, maxIdx);
        moved = true;
    }
    if (const int dy = std::exchange(win_.pendingThumbMoveY, 0); dy != 0) {
        if (m.galleryMode && m.rows > 0) {
            const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;
            const ThumbTileBox curBox = m.tileAt(static_cast<size_t>(idx), win_.thumbLayout.cellSize, pad);
            const float targetCx = curBox.x + curBox.w * 0.5f;
            const int targetRow = std::clamp(curBox.row + dy, 0, m.rows - 1);
            size_t rStart = 0, rEnd = 0;
            m.rowRange(targetRow, win_.thumbFiles.size(), rStart, rEnd);
            if (rEnd > rStart) {
                size_t bestIdx = rStart;
                float bestDist = 1e9f;
                for (size_t cand = rStart; cand < rEnd; cand++) {
                    const ThumbTileBox cb = m.tileAt(cand, win_.thumbLayout.cellSize, pad);
                    const float dist = std::abs((cb.x + cb.w * 0.5f) - targetCx);
                    if (dist < bestDist) {
                        bestDist = dist;
                        bestIdx = cand;
                    }
                }
                idx = static_cast<ptrdiff_t>(bestIdx);
            }
        } else {
            idx = std::clamp<ptrdiff_t>(idx + static_cast<ptrdiff_t>(dy) * m.cols, 0, maxIdx);
        }
        moved = true;
    }
    if (const int page = std::exchange(win_.pendingThumbPage, 0); page != 0) {
        const int pad = win_.explorerChromeVisible ? 8 : win_.thumbLayout.pageMargin;
        if (m.galleryMode && m.rows > 0) {
            const double targetScrollY = std::clamp(
                    win_.thumbScrollY + static_cast<double>(page) * std::max(100.0, static_cast<double>(m.gridH) * 0.85),
                    0.0, m.maxScrollY);
            win_.thumbScrollY = targetScrollY;
            int firstR = 0, lastR = -1;
            m.visibleRowRange(win_.thumbScrollY, pad, firstR, lastR);
            size_t rStart = 0, rEnd = 0;
            m.rowRange(page > 0 ? lastR : firstR, win_.thumbFiles.size(), rStart, rEnd);
            if (rEnd > rStart) {
                idx = static_cast<ptrdiff_t>(rStart);
            }
            selectIndex(static_cast<size_t>(idx), false, selectMode);
            win_.thumbQueueDirty = true;
            win_.thumbGridDirty = true;
            win_.uiDirty = true;
            win_.needsRender = true;
            moved = false;
        } else {
            const int pageRows = std::max(1, m.visibleRows);
            const int curRow = static_cast<int>(idx / static_cast<ptrdiff_t>(m.cols));
            const int curCol = static_cast<int>(idx % static_cast<ptrdiff_t>(m.cols));
            const int curTopRow = std::clamp(
                    static_cast<int>(std::floor((win_.thumbScrollY + 0.5) / static_cast<double>(m.stepY))),
                    0, std::max(0, m.rows - 1));
            const int maxTopRow = std::max(0, m.rows - pageRows);
            const int nextTopRow = std::clamp(curTopRow + page * pageRows, 0, maxTopRow);
            const int nextRow = std::clamp(curRow + page * pageRows, 0, std::max(0, m.rows - 1));
            idx = std::clamp<ptrdiff_t>(
                    static_cast<ptrdiff_t>(nextRow) * m.cols + curCol, 0, maxIdx);

            // Advance the page viewport directly in whole-row steps so grid lines never shift.
            const double targetScrollY = std::clamp(
                    static_cast<double>(nextTopRow) * static_cast<double>(m.stepY), 0.0, m.maxScrollY);
            if (targetScrollY != win_.thumbScrollY) {
                win_.thumbScrollY = targetScrollY;
                win_.thumbQueueDirty = true;
                win_.thumbGridDirty = true;
                win_.needsRender = true;
            }
            selectIndex(static_cast<size_t>(idx), false, selectMode);
            ensureSelectedVisible(fbW, fbH);
            win_.thumbQueueDirty = true;
            win_.thumbGridDirty = true;
            win_.needsRender = true;
            moved = false;
        }
    }
    if (moved) {
        selectIndex(static_cast<size_t>(idx), true, selectMode);
    }
}

