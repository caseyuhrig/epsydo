#include "explorer_window.hpp"
#include "settings.hpp"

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

void ExplorerWindow::adjustThumbCellSize(const int deltaPx) {
    if (!thumbnailMode || deltaPx == 0) return;
    const int next = std::clamp(thumbLayout.cellSize + deltaPx, 96, 512);
    if (next == thumbLayout.cellSize) return;

    const int fbW = active().viewportWidth;
    const int fbH = active().viewportHeight;
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;

    // Keep the tile under the cursor (or top visible tile) anchored in place while scaling
    // instead of scrolling/jumping back to thumbSelected.
    std::optional<size_t> anchorIdx;
    double anchorOffsetFromGridTop = 0.0;
    if (!thumbFiles.empty() && fbW > 0 && fbH > 0) {
        const ThumbGridMetrics oldM = computeThumbMetrics(fbW, fbH);
        if (activeWindow() != nullptr) {
            double cx = 0.0, cy = 0.0;
            glfwGetCursorPos(activeWindow(), &cx, &cy);
            const int hit = hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
            if (hit >= 0 && static_cast<size_t>(hit) < thumbFiles.size()) {
                anchorIdx = static_cast<size_t>(hit);
            }
        }
        if (!anchorIdx.has_value()) {
            int firstRow = 0, lastRow = -1;
            oldM.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
            if (lastRow >= firstRow) {
                size_t rowStart = 0, rowEnd = 0;
                oldM.rowRange(firstRow, thumbFiles.size(), rowStart, rowEnd);
                if (rowStart < thumbFiles.size()) {
                    anchorIdx = rowStart;
                }
            }
        }
        if (anchorIdx.has_value()) {
            const ThumbTileBox oldBox = oldM.tileAt(*anchorIdx, thumbLayout.cellSize, pad);
            anchorOffsetFromGridTop = static_cast<double>(oldBox.y) - thumbScrollY;
        }
    }

    thumbLayout.cellSize = next;
    updateFolderSettings([next](AppSettings& s) { s.thumbCellSize = next; });

    if (!thumbFiles.empty() && fbW > 0 && fbH > 0) {
        const ThumbGridMetrics newM = computeThumbMetrics(fbW, fbH);
        if (anchorIdx.has_value()) {
            const ThumbTileBox newBox = newM.tileAt(*anchorIdx, thumbLayout.cellSize, pad);
            thumbScrollY = std::clamp(
                    static_cast<double>(newBox.y) - anchorOffsetFromGridTop,
                    0.0, newM.maxScrollY);
        } else {
            thumbScrollY = std::clamp(thumbScrollY, 0.0, newM.maxScrollY);
        }
    }

    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    needsRender = true;
}

void ExplorerWindow::populateThumbAspectRatios(const bool probeUncachedImages) {
    thumbAspectRatios.assign(thumbFiles.size(), 1.0f);
    int probedCount = 0;
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (isThumbDirectory(i)) {
            thumbAspectRatios[i] = 1.0f;
            continue;
        }
        if (const auto slotIt = thumbFileToSlot.find(i); slotIt != thumbFileToSlot.end()) {
            const ThumbGpuSlot& slot = thumbGpuSlots[slotIt->second];
            if (slot.isFullFrameThumb && slot.width > 0 && slot.height > 0) {
                const float ar = std::clamp(
                        static_cast<float>(slot.width) / static_cast<float>(slot.height), 0.45f, 2.8f);
                thumbAspectRatios[i] = ar;
                if (shared != nullptr && !slot.pathKey.empty()) {
                    shared->cacheAspectRatio(slot.pathKey, ar);
                }
                continue;
            }
        }
        const std::string key = utf8FromPath(thumbFiles[i]);
        if (shared != nullptr) {
            if (const auto it = shared->aspectRatioCache.find(key); it != shared->aspectRatioCache.end()) {
                thumbAspectRatios[i] = it->second;
                continue;
            }
        }
        if (probeUncachedImages && probedCount < 48 && FolderIndex::isSupportedImageExtension(thumbFiles[i])) {
            int w = 0, h = 0, ch = 0;
            if (probeImageDimensions(thumbFiles[i], w, h, ch) && w > 0 && h > 0) {
                const float ar = std::clamp(
                        static_cast<float>(w) / static_cast<float>(h), 0.45f, 2.8f);
                thumbAspectRatios[i] = ar;
                if (shared != nullptr) {
                    shared->cacheAspectRatio(key, ar);
                }
            }
            probedCount++;
        }
    }
    thumbAspectGen++;
    cachedGalleryValid = false;
}

ThumbGridMetrics ExplorerWindow::computeThumbMetrics(const int fbWidth, const int fbHeight) const {
    const int gx = explorerRegions.gridRect.valid()
            ? std::max(0, static_cast<int>(std::lround(explorerRegions.gridRect.x0)))
            : 0;
    const int gy = explorerRegions.gridRect.valid()
            ? std::max(0, static_cast<int>(std::lround(explorerRegions.gridRect.y0)))
            : 0;
    const int gw = explorerRegions.gridRect.valid()
            ? std::max(1, static_cast<int>(std::lround(explorerRegions.gridRect.width())))
            : std::max(1, fbWidth);
    const int gh = explorerRegions.gridRect.valid()
            ? std::max(1, static_cast<int>(std::lround(explorerRegions.gridRect.height())))
            : std::max(1, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;

    if (thumbGalleryMode) {
        if (cachedGalleryValid &&
            cachedGalleryFbW == fbWidth &&
            cachedGalleryFbH == fbHeight &&
            cachedGalleryGridX == gx &&
            cachedGalleryGridW == gw &&
            cachedGalleryGridH == gh &&
            cachedGalleryCellSize == thumbLayout.cellSize &&
            cachedGalleryChrome == explorerChromeVisible &&
            cachedGalleryFolderGen == thumbFolderGen &&
            cachedGalleryAspectGen == thumbAspectGen &&
            cachedGalleryFileCount == thumbFiles.size() &&
            cachedGalleryDirCount == thumbDirCount) {
            return cachedGalleryMetrics;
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
            m.stepX = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
            m.stepY = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
            m.gridLeft = gx + pad;

            const float gap = static_cast<float>(thumbLayout.thumbGap);
            const float targetH = static_cast<float>(thumbLayout.cellSize);
            const float usableW = std::max(targetH, static_cast<float>(gw - 2 * pad - rightReserve));
            m.cols = std::max(1, static_cast<int>(std::floor((usableW + gap) / (targetH + gap))));
            m.visibleRows = std::max(1, static_cast<int>(std::floor((static_cast<float>(gh - 2 * pad) + gap) / (targetH + gap))));

            const size_t n = thumbFiles.size();
            m.tiles.resize(n);
            float curY = static_cast<float>(pad);

            auto emitRow = [&](const size_t start, const size_t end, const float rowH, const bool justifyToEdge) {
                if (end <= start) return;
                const int rowIdx = static_cast<int>(m.rowSpans.size());
                const float hRounded = std::max(40.0f, std::round(rowH));
                float x = static_cast<float>(m.gridLeft);
                const float rightEdge = static_cast<float>(m.gridLeft) + usableW;
                for (size_t i = start; i < end; i++) {
                    const float ar = (i < thumbAspectRatios.size()) ? thumbAspectRatios[i] : 1.0f;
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
                const float ar = (i < thumbAspectRatios.size()) ? thumbAspectRatios[i] : 1.0f;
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
                : buildGalleryWithReserve(thumbLayout.scrollbarSpace());
        cachedGalleryMetrics = finalM;
        cachedGalleryValid = true;
        cachedGalleryFbW = fbWidth;
        cachedGalleryFbH = fbHeight;
        cachedGalleryGridX = gx;
        cachedGalleryGridW = gw;
        cachedGalleryGridH = gh;
        cachedGalleryCellSize = thumbLayout.cellSize;
        cachedGalleryChrome = explorerChromeVisible;
        cachedGalleryFolderGen = thumbFolderGen;
        cachedGalleryAspectGen = thumbAspectGen;
        cachedGalleryFileCount = thumbFiles.size();
        cachedGalleryDirCount = thumbDirCount;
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
        m.stepX = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
        m.stepY = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);

        const int usableW = std::max(thumbLayout.cellSize, gw - 2 * pad - rightReserve);
        m.cols = std::max(1, (usableW + thumbLayout.thumbGap) / m.stepX);
        const int totalGridW = m.cols * thumbLayout.cellSize + (m.cols - 1) * thumbLayout.thumbGap;
        m.gridLeft = gx + (explorerChromeVisible
                ? pad
                : std::max(pad, (gw - rightReserve - totalGridW) / 2));

        m.rows = thumbFiles.empty()
                ? 0
                : static_cast<int>((thumbFiles.size() + static_cast<size_t>(m.cols) - 1) / static_cast<size_t>(m.cols));
        m.visibleRows = std::max(1, (gh - 2 * pad + thumbLayout.thumbGap) / m.stepY);

        const int contentH = m.rows == 0
                ? gh
                : (2 * pad + m.rows * thumbLayout.cellSize + std::max(0, m.rows - 1) * thumbLayout.thumbGap);
        m.maxScrollY = std::max(0.0, static_cast<double>(contentH - gh));
        return m;
    };

    ThumbGridMetrics noBar = layoutWithReserve(0);
    if (noBar.maxScrollY <= 0.0) {
        return noBar;
    }
    return layoutWithReserve(thumbLayout.scrollbarSpace());
}

int ExplorerWindow::hitTestThumbnail(const int clientX, const int clientY) const {
    if (!thumbnailMode || thumbFiles.empty()) return -1;
    const int fbWidth = active().viewportWidth;
    const int fbHeight = active().viewportHeight;
    if (fbWidth <= 0 || fbHeight <= 0) return -1;
    if (explorerRegions.gridRect.valid() &&
        !explorerRegions.gridRect.contains(static_cast<float>(clientX), static_cast<float>(clientY))) {
        return -1;
    }

    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    const double contentY = static_cast<double>(clientY - m.gridY) + thumbScrollY;
    if (m.galleryMode) {
        int firstRow = 0, lastRow = -1;
        m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
        const float px = static_cast<float>(clientX);
        const float py = static_cast<float>(contentY);
        for (int row = firstRow; row <= lastRow; row++) {
            size_t rStart = 0, rEnd = 0;
            m.rowRange(row, thumbFiles.size(), rStart, rEnd);
            for (size_t idx = rStart; idx < rEnd; idx++) {
                const ThumbTileBox b = m.tileAt(idx, thumbLayout.cellSize, pad);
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
    if (inCellX >= thumbLayout.cellSize || inCellY >= thumbLayout.cellSize) return -1;

    const size_t idx = static_cast<size_t>(row) * static_cast<size_t>(m.cols) + static_cast<size_t>(col);
    if (idx >= thumbFiles.size()) return -1;
    return static_cast<int>(idx);
}

std::vector<uint8_t> ExplorerWindow::renderThumbPlaceholderRgba(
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

void ExplorerWindow::uploadThumbPlaceholderLayer(const uint32_t layer, const std::vector<uint8_t>& rgba) {
    auto mips = ThumbCache::buildMipChain(
            rgba.data(), ThumbCache::MAX_THUMB_DIM, ThumbCache::MAX_THUMB_DIM, /*opaqueEdgeClamp=*/true);
    const size_t uploadLevels = std::min<size_t>(mips.size(), THUMB_TEXTURE_MIP_LEVELS);
    for (uint8_t level = 0; level < uploadLevels; level++) {
        auto& m = mips[level];
        thumbArrayTexture->setImage(*engine, level,
                0, 0, layer,
                static_cast<uint32_t>(m.width),
                static_cast<uint32_t>(m.height),
                1,
                pixelBufferFromVector(std::move(m.rgba),
                        filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
    }
}

void ExplorerWindow::ensureThumbResourcesInitialized() {
    if (thumbArrayTexture != nullptr) return;

    thumbArrayTexture = filament::Texture::Builder()
            .width(ThumbCache::MAX_THUMB_DIM)
            .height(ThumbCache::MAX_THUMB_DIM)
            .depth(THUMB_GPU_LAYERS)
            .levels(THUMB_TEXTURE_MIP_LEVELS)
            .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
            .format(filament::Texture::InternalFormat::SRGB8_A8)
            .build(*engine);

    static const std::vector<uint8_t> kLoadingPlaceholder = renderThumbPlaceholderRgba(
            ThumbCache::MAX_THUMB_DIM, "Rendering...",
            28, 31, 37, 46, 51, 61, 168, 178, 194);
    static const std::vector<uint8_t> kFailedPlaceholder = renderThumbPlaceholderRgba(
            ThumbCache::MAX_THUMB_DIM, "Unavailable",
            44, 24, 26, 72, 38, 42, 204, 150, 154);
    uploadThumbPlaceholderLayer(THUMB_LOADING_LAYER, kLoadingPlaceholder);
    uploadThumbPlaceholderLayer(THUMB_FAILED_LAYER, kFailedPlaceholder);

    if (thumbMaterialInstance == nullptr) {
        thumbMaterialInstance = shared->thumbMaterial->createInstance();
        thumbMaterialInstance->setParameter("background", float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
    }
    thumbMaterialInstance->setParameter("thumbs", thumbArrayTexture, thumbArraySampler());
    // Submit the array texture allocation and placeholder uploads immediately instead of batching
    // them with dozens of subsequent thumbnail staging copies.
    engine->flush();

    thumbCache.start();
}

void ExplorerWindow::ensureSelectedThumbVisible(const int fbWidth, const int fbHeight) {
    if (thumbFiles.empty()) {
        thumbScrollY = 0.0;
        return;
    }
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    thumbScrollY = std::clamp(thumbScrollY, 0.0, m.maxScrollY);

    const size_t selIdx = std::min(thumbSelected, thumbFiles.size() - 1);
    const ThumbTileBox box = m.tileAt(selIdx, thumbLayout.cellSize, pad);
    const double tileTop = static_cast<double>(box.y);
    const double tileBottom = static_cast<double>(box.y + box.h);
    if (tileTop - pad < thumbScrollY) {
        thumbScrollY = std::max(0.0, tileTop - pad);
    } else if (tileBottom + pad > thumbScrollY + m.gridH) {
        thumbScrollY = std::min(m.maxScrollY, tileBottom + pad - m.gridH);
    }
}

bool ExplorerWindow::allVisibleThumbsReady(const int fbWidth, const int fbHeight) const {
    if (thumbFiles.empty()) return true;
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    int firstVisibleRow = 0, lastVisibleRow = -1;
    m.visibleRowRange(thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        for (size_t idx = rowStart; idx < rowEnd; idx++) {
            if (thumbFileToSlot.find(idx) == thumbFileToSlot.end() &&
                thumbFailedIndices.find(idx) == thumbFailedIndices.end()) {
                return false;
            }
        }
    }
    return true;
}

void ExplorerWindow::preloadVisibleThumbsBeforePresent(const int fbWidth, const int fbHeight, const int maxWaitMs) {
    if (thumbFiles.empty() || thumbArrayTexture == nullptr) return;
    scheduleVisibleThumbnails(fbWidth, fbHeight);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxWaitMs);
    while (!allVisibleThumbsReady(fbWidth, fbHeight)) {
        bool uploadedBatch = false;
        while (pollAndUploadCompletedThumbs()) {
            uploadedBatch = true;
            // Flush each small batch so staging buffers submit & recycle incrementally on the GPU.
            engine->flush();
        }
        if (allVisibleThumbsReady(fbWidth, fbHeight)) break;
        if (!thumbCache.hasFastPendingWork()) break;
        if (std::chrono::steady_clock::now() >= deadline) break;
        if (!uploadedBatch) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    while (pollAndUploadCompletedThumbs()) {
        engine->flush();
    }
}

void ExplorerWindow::scheduleVisibleThumbnails(const int fbWidth, const int fbHeight) {
    if (thumbFiles.empty()) return;
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
    int firstVisibleRow = 0, lastVisibleRow = -1;
    m.visibleRowRange(thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
    if (lastVisibleRow < firstVisibleRow) return;

    // Skip locking ThumbCache & waking worker threads when a 1px window resize
    // didn't change the visible tile rows, columns, folder generation, or selection.
    if (!thumbQueueDirty &&
        lastScheduledThumbGen == thumbFolderGen &&
        lastScheduledFirstRow == firstVisibleRow &&
        lastScheduledLastRow == lastVisibleRow &&
        lastScheduledCols == m.cols &&
        lastScheduledSelected == thumbSelected) {
        return;
    }
    lastScheduledThumbGen = thumbFolderGen;
    lastScheduledFirstRow = firstVisibleRow;
    lastScheduledLastRow = lastVisibleRow;
    lastScheduledCols = m.cols;
    lastScheduledSelected = thumbSelected;

    // Preload more than a full page ahead and behind so PgDn/PgUp lands on already-uploaded GPU tiles.
    const int lookaheadRows = std::max(4, m.visibleRows + 2);
    const int preFirstRow = std::max(0, firstVisibleRow - lookaheadRows);
    const int preLastRow = std::min(std::max(0, m.rows - 1), lastVisibleRow + lookaheadRows);

    std::vector<size_t> missingVisible;
    std::vector<size_t> missingLookahead;

    const bool wantFullRes = (thumbLayout.cellSize > THUMB_PACKED_CELL_THRESHOLD);
    auto inspectRow = [&](const int row, const uint64_t tick, std::vector<size_t>& outMissing, const bool upgradePacked) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        for (size_t idx = rowStart; idx < rowEnd; idx++) {
            if (const auto it = thumbFileToSlot.find(idx); it != thumbFileToSlot.end()) {
                ThumbGpuSlot& gs = thumbGpuSlots[it->second];
                gs.lastUsedTick = tick;
                if (upgradePacked && wantFullRes && gs.packedQuadrant) {
                    outMissing.push_back(idx);
                }
                continue;
            }
            if (thumbFailedIndices.find(idx) != thumbFailedIndices.end()) continue;
            outMissing.push_back(idx);
        }
    };

    // Touch lookahead rows with an earlier tick, then visible rows with the newest tick so LRU
    // eviction always preserves the visible page first, then adjacent pages. Cap lookahead to the
    // remaining GPU slots so preloading never evicts visible thumbnails.
    size_t visibleCount = 0;
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
        if (rowEnd > rowStart) visibleCount += (rowEnd - rowStart);
    }
    const size_t slotBudget = wantFullRes ? THUMB_DYNAMIC_LAYERS : THUMB_DYNAMIC_SLOTS;
    size_t lookaheadBudget = (slotBudget > visibleCount + 1)
            ? (slotBudget - visibleCount - 1)
            : 0;
    const uint64_t lookaheadTick = ++thumbLruTick;
    auto inspectLookaheadRow = [&](const int row) {
        if (lookaheadBudget == 0) return;
        size_t rowStart = 0, rowEnd = 0;
        m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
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

    const uint64_t visibleTick = ++thumbLruTick;
    // Always prioritize the currently selected thumbnail first if it hasn't finished rendering yet.
    bool selectedQueuedFirst = false;
    if (thumbSelected < thumbFiles.size()) {
        if (const auto it = thumbFileToSlot.find(thumbSelected); it != thumbFileToSlot.end()) {
            ThumbGpuSlot& gs = thumbGpuSlots[it->second];
            gs.lastUsedTick = visibleTick;
            if (wantFullRes && gs.packedQuadrant) {
                missingVisible.push_back(thumbSelected);
                selectedQueuedFirst = true;
            }
        } else if (thumbFailedIndices.find(thumbSelected) == thumbFailedIndices.end()) {
            missingVisible.push_back(thumbSelected);
            selectedQueuedFirst = true;
        }
    }
    for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
        inspectRow(row, visibleTick, missingVisible, /*upgradePacked=*/true);
    }
    if (selectedQueuedFirst && missingVisible.size() > 1) {
        // Remove duplicate of thumbSelected if it also appeared in the visible row scan.
        missingVisible.erase(
                std::remove(missingVisible.begin() + 1, missingVisible.end(), thumbSelected),
                missingVisible.end());
    }

    missingVisible.insert(missingVisible.end(), missingLookahead.begin(), missingLookahead.end());
    thumbCache.setPriorityQueue(thumbFolderGen, missingVisible);
    thumbQueueDirty = false;
}

void ExplorerWindow::invalidateFolderThumbForDir(const std::filesystem::path& dirPath) {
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
        if (shared != nullptr && !targetKey.empty()) {
            for (const auto& win : shared->windows) {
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

bool ExplorerWindow::pollAndUploadCompletedThumbs() {
    if (!thumbnailMode || thumbArrayTexture == nullptr) return false;
    std::vector<CompletedThumb> ready;
    ready.reserve(16);
    thumbCache.pollCompleted(ready, 16);

    std::vector<CompletedThumb> readyMedia;
    if (shared != nullptr) {
        const MediaArtMode artMode = useMoviePosters
                ? MediaArtMode::MoviePoster
                : MediaArtMode::LandscapeCard;
        readyMedia.reserve(8);
        shared->mediaArt.pollCompleted(windowId, thumbFolderGen, artMode, readyMedia, 8);
    }
    if (ready.empty() && readyMedia.empty()) return false;

    bool changed = false;
    auto uploadOne = [&](CompletedThumb& done, const bool isMediaArtUpgrade) {
        if (done.folderGeneration != thumbFolderGen) return;
        if (done.failed || done.mips.empty() ||
            done.width <= 0 || done.height <= 0 ||
            done.width > ThumbCache::MAX_THUMB_DIM || done.height > ThumbCache::MAX_THUMB_DIM) {
            if (!isMediaArtUpgrade) {
                thumbFailedIndices.insert(done.fileIndex);
                changed = true;
            }
            return;
        }

        if (!done.mediaTitle.empty() && done.fileIndex < thumbMediaOverlays.size()) {
            const std::string cleanTitle = media_art::cleanServiceTitleForDisplay(done.mediaTitle);
            if (!cleanTitle.empty()) {
                std::string cacheKey;
                if (thumbMediaOverlays[done.fileIndex].has_value()) {
                    cacheKey = thumbMediaOverlays[done.fileIndex]->cacheKey;
                } else if (done.fileIndex < thumbFiles.size() && !isThumbDirectory(done.fileIndex)) {
                    const media_art::ParsedMediaQuery q = media_art::parseMediaTitle(thumbFiles[done.fileIndex], false);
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
                        thumbMediaOverlays[done.fileIndex] = std::move(info);
                        changed = true;
                    }
                }
                if (!cacheKey.empty()) {
                    if (shared != nullptr) {
                        shared->cacheMediaTitle(cacheKey, cleanTitle);
                    }
                    for (auto& ov : thumbMediaOverlays) {
                        if (ov.has_value() && ov->cacheKey == cacheKey && ov->title != cleanTitle) {
                            ov->title = cleanTitle;
                            changed = true;
                        }
                    }
                }
            }
        }

        const bool wantPacked = (thumbLayout.cellSize <= THUMB_PACKED_CELL_THRESHOLD) &&
                (done.mips.size() > THUMB_TEXTURE_MIP_LEVELS);
        bool usePacked = wantPacked;
        uint32_t slotIdx = 0;
        uint32_t oldSlotToRelease = UINT32_MAX;

        auto clearSlot = [&](const uint32_t idx) {
            ThumbGpuSlot& s = thumbGpuSlots[idx];
            if (s.occupied && s.folderGeneration == thumbFolderGen) {
                const auto mapIt = thumbFileToSlot.find(s.fileIndex);
                if (mapIt != thumbFileToSlot.end() && mapIt->second == idx) {
                    thumbFileToSlot.erase(mapIt);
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
            const ThumbGpuSlot& s0 = thumbGpuSlots[ThumbGpuSlot::slotOf(layer, 0)];
            return s0.occupied && !s0.packedQuadrant;
        };
        auto layerIsEmpty = [&](const uint32_t layer) {
            for (uint32_t q = 0; q < THUMB_QUADRANTS_PER_LAYER; q++) {
                if (thumbGpuSlots[ThumbGpuSlot::slotOf(layer, q)].occupied) return false;
            }
            return true;
        };

        bool reuseExistingSlot = false;
        if (const auto existing = thumbFileToSlot.find(done.fileIndex); existing != thumbFileToSlot.end()) {
            const uint32_t curIdx = existing->second;
            const ThumbGpuSlot& cur = thumbGpuSlots[curIdx];
            if (cur.occupied && cur.folderGeneration == thumbFolderGen) {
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
                        if (!thumbGpuSlots[cand].occupied) {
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
                            const ThumbGpuSlot& gs = thumbGpuSlots[cand];
                            if (!gs.occupied) continue;
                            if (gs.folderGeneration != thumbFolderGen) {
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
                            const ThumbGpuSlot& gs = thumbGpuSlots[ThumbGpuSlot::slotOf(layer, q)];
                            if (!gs.occupied) continue;
                            if (gs.folderGeneration == thumbFolderGen) layerHasActive = true;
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

        thumbLruTick++;
        ThumbGpuSlot& gpuSlot = thumbGpuSlots[slotIdx];
        gpuSlot.occupied = true;
        gpuSlot.packedQuadrant = usePacked;
        gpuSlot.folderGeneration = thumbFolderGen;
        gpuSlot.fileIndex = done.fileIndex;
        gpuSlot.pathKey = (done.fileIndex < thumbFiles.size()) ? utf8FromPath(thumbFiles[done.fileIndex]) : std::string{};
        gpuSlot.width = done.width;
        gpuSlot.height = done.height;
        gpuSlot.bottomIsLight = done.bottomIsLight;
        gpuSlot.isFullFrameThumb = done.isFullFrameThumb;
        gpuSlot.fromMediaArt = done.fromMediaArt || isMediaArtUpgrade;
        gpuSlot.isMoviePoster = done.isMoviePoster;
        gpuSlot.fileStamp = (done.fileIndex < thumbFiles.size() && !isThumbDirectory(done.fileIndex))
                ? file_utils::readFileStamp(thumbFiles[done.fileIndex])
                : file_utils::FileStamp{};
        gpuSlot.lastUsedTick = thumbLruTick;
        thumbFileToSlot[done.fileIndex] = slotIdx;
        thumbFailedIndices.erase(done.fileIndex);

        if (done.colorMask != 0 && shared != nullptr && !gpuSlot.pathKey.empty()) {
            shared->cacheColorMask(gpuSlot.pathKey, done.colorMask);
        }
        if (done.isFullFrameThumb && done.width > 0 && done.height > 0) {
            const float ar = std::clamp(
                    static_cast<float>(done.width) / static_cast<float>(done.height), 0.45f, 2.8f);
            if (shared != nullptr && !gpuSlot.pathKey.empty()) {
                shared->cacheAspectRatio(gpuSlot.pathKey, ar);
            }
            if (done.fileIndex < thumbAspectRatios.size() &&
                std::abs(thumbAspectRatios[done.fileIndex] - ar) > 0.02f) {
                thumbAspectRatios[done.fileIndex] = ar;
                thumbAspectGen++;
                cachedGalleryValid = false;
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
            thumbArrayTexture->setImage(*engine, level,
                    baseOffX >> level, baseOffY >> level, gpuLayer,
                    static_cast<uint32_t>(m.width), static_cast<uint32_t>(m.height), 1,
                    pixelBufferFromVector(std::move(m.rgba),
                            filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE));
        }
        if ((done.freshlyGenerated || isMediaArtUpgrade) &&
            folderThumbInvalidatedGen != thumbFolderGen) {
            folderThumbInvalidatedGen = thumbFolderGen;
            invalidateFolderThumbForDir(activeFolderPath());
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

void ExplorerWindow::stopVideoPreview() {
    if (shared != nullptr) {
        shared->flushAudioHoverVolumeIfDue(/*force=*/true);
    }
    if (hoverPreview.stop()) {
        thumbGridDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::updateVideoHoverTarget(const int hitIndex) {
    hoverPreview.updateTarget(*this, hitIndex);
}

void ExplorerWindow::tickVideoPreview() {
    hoverPreview.tick(*this);
}

void ExplorerWindow::scrollGridToThumbTop(const float desiredThumbY0) {
    const UiRect& tr = explorerRegions.gridScrollbarTrack;
    const UiRect& th = explorerRegions.gridScrollbarThumb;
    if (!tr.valid() || !th.valid() || explorerState.gridMaxScrollY <= 0.0) return;
    const float travel = std::max(1.0f, tr.height() - th.height());
    const double frac = std::clamp(static_cast<double>(desiredThumbY0 - tr.y0) / static_cast<double>(travel), 0.0, 1.0);
    const double next = frac * explorerState.gridMaxScrollY;
    if (std::abs(next - thumbScrollY) > 0.1) {
        thumbScrollY = next;
        thumbQueueDirty = true;
        thumbGridDirty = true;
        uiDirty = true;
        needsRender = true;
    }
}

void ExplorerWindow::rebuildThumbGridMesh(const int fbWidth, const int fbHeight) {
    if (thumbArrayTexture == nullptr) return;
    const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
    thumbScrollY = std::clamp(thumbScrollY, 0.0, m.maxScrollY);
    currentVisibleCaptions.clear();
    currentVisibleTvOverlays.clear();
    currentSelectedTiles.clear();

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
    const float bgR = explorerTheme.contentBg.rf();
    const float bgG = explorerTheme.contentBg.gf();
    const float bgB = explorerTheme.contentBg.bf();
    appendQuad(0.0f, 0.0f, static_cast<float>(m.fbWidth), static_cast<float>(m.fbHeight),
            bgR, bgG, bgB, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, false);

    std::vector<UiRect>& selectedRects = currentSelectedTiles;
    UiRect focusRect;  // Only set when the focused item is not selected.
    const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;

    if (!thumbFiles.empty()) {
        int firstRow = 0, lastRow = -1;
        m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);

        const float invAtlas = 1.0f / static_cast<float>(ThumbCache::MAX_THUMB_DIM);

        for (int row = firstRow; row <= lastRow; row++) {
            size_t rowStart = 0, rowEnd = 0;
            m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);

            for (size_t idx = rowStart; idx < rowEnd; idx++) {
                const ThumbTileBox box = m.tileAt(idx, thumbLayout.cellSize, pad);
                const float cellX = box.x;
                const float cellY = static_cast<float>(m.gridY) + box.y - static_cast<float>(thumbScrollY);
                const float cellW = box.w;
                const float cellH = box.h;

                const UiRect cellRect{cellX, cellY, cellX + cellW, cellY + cellH};
                if (thumbSelection.contains(thumbFiles[idx])) {
                    selectedRects.push_back(cellRect);
                } else if (idx == thumbSelected) {
                    focusRect = cellRect;
                }

                const bool failed = thumbFailedIndices.find(idx) != thumbFailedIndices.end();
                const auto slotIt = thumbFileToSlot.find(idx);
                const bool loaded = (slotIt != thumbFileToSlot.end());
                const bool useVideoPreview = hoverPreview.hasFrameFor(idx);
                const bool isNonImage = isThumbDirectory(idx) || !FolderIndex::isSupportedImageExtension(thumbFiles[idx]);
                bool bottomLight = !explorerTheme.darkMode;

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
                    bottomLight = !explorerTheme.darkMode;
                }

                if (loaded || useVideoPreview) {
                    const uint32_t slotIdx = useVideoPreview ? 0u : slotIt->second;
                    const uint32_t gpuLayer = useVideoPreview
                            ? THUMB_VIDEO_PREVIEW_LAYER
                            : ThumbGpuSlot::layerOf(slotIdx);
                    const bool isPacked = !useVideoPreview && thumbGpuSlots[slotIdx].packedQuadrant;
                    const float originX = isPacked
                            ? static_cast<float>(ThumbGpuSlot::quadOriginX(ThumbGpuSlot::quadOf(slotIdx)))
                            : 0.0f;
                    const float originY = isPacked
                            ? static_cast<float>(ThumbGpuSlot::quadOriginY(ThumbGpuSlot::quadOf(slotIdx)))
                            : 0.0f;
                    const int srcW = useVideoPreview ? hoverPreview.frameWidth() : thumbGpuSlots[slotIdx].width;
                    const int srcH = useVideoPreview ? hoverPreview.frameHeight() : thumbGpuSlots[slotIdx].height;
                    const bool isSlotFullFrame = useVideoPreview ? !hoverPreview.isAudio() : thumbGpuSlots[slotIdx].isFullFrameThumb;
                    const bool slotBottomIsLight = loaded ? thumbGpuSlots[slotIt->second].bottomIsLight : false;
                    bottomLight = !explorerTheme.darkMode;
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
                        const bool isDirTile = isThumbDirectory(idx);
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
                                    !isDirTile && isSupportedAudioExtension(thumbFiles[idx]);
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

                if (thumbCaptionsVisible) {
                    currentVisibleCaptions.push_back({
                        cellX,
                        cellY,
                        cellX + cellW,
                        cellY + cellH,
                        cachedThumbFilenameUtf8(idx),
                        bottomLight
                    });
                }

                if (idx < thumbMediaOverlays.size() && thumbMediaOverlays[idx].has_value() && !useVideoPreview) {
                    const bool isSlotMoviePoster = loaded && thumbGpuSlots[slotIt->second].isMoviePoster;
                    const bool isSlotMediaArt = loaded && thumbGpuSlots[slotIt->second].fromMediaArt;
                    const media_art::MediaOverlayInfo& mediaOv = *thumbMediaOverlays[idx];
                    const bool isNonWidePersonalClip =
                            (mediaOv.kind == media_art::MediaQueryKind::Movie) &&
                            loaded && !isSlotMediaArt &&
                            thumbGpuSlots[slotIt->second].width > 0 &&
                            thumbGpuSlots[slotIt->second].height > 0 &&
                            (static_cast<float>(thumbGpuSlots[slotIt->second].width) /
                             static_cast<float>(thumbGpuSlots[slotIt->second].height)) < 1.25f;
                    if (!isSlotMoviePoster && !isNonWidePersonalClip && (!useMoviePosters || loaded)) {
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
                        tvOv.isSelectedMulti = (thumbSelection.size() > 1 && thumbSelection.contains(thumbFiles[idx]));
                        tvOv.isStarred = (!isThumbDirectory(idx) && favorites.contains(thumbFiles[idx]));
                        currentVisibleTvOverlays.push_back(std::move(tvOv));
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
    if (thumbLayout.thumbBorder > 0) {
        const float b = std::max(static_cast<float>(thumbLayout.thumbBorder),
                (thumbSelection.size() > 1) ? 3.0f : (explorerChromeVisible ? 2.0f : 1.0f));
        for (const UiRect& r : selectedRects) appendOutline(r, b, explorerTheme.accent);
        if (focusRect.valid()) appendOutline(focusRect, 1.0f, explorerTheme.textSecondary);
    }

    // Main grid scrollbar is rendered in buildExplorerUiMesh() with slim Win11 Fluent styling & arrows.

    thumbGridMesh.upload(engine, scene, thumbMaterialInstance,
            std::move(vertices), std::move(indices),
            configureThumbVertex,
            /*priority=*/4, /*cull=*/false,
            /*minVertexCapacity=*/4096, /*minIndexCapacity=*/6144,
            DynamicRenderableMesh<ThumbVertex, uint32_t>::defaultUnitBounds(),
            /*addToScene=*/thumbnailMode);

    thumbGridDirty = false;
    starDirty = true;
    uiDirty = true;
}

std::filesystem::path ExplorerWindow::focusedThumbPath() const {
    return thumbSelected < thumbFiles.size() ? thumbFiles[thumbSelected] : std::filesystem::path{};
}

std::optional<size_t> ExplorerWindow::activeThumbIndex() const {
    if (thumbSelection.empty()) return std::nullopt;
    if (thumbSelected < thumbFiles.size() && thumbSelection.contains(thumbFiles[thumbSelected])) return thumbSelected;
    for (size_t i = 0; i < thumbFiles.size(); i++) {
        if (thumbSelection.contains(thumbFiles[i])) return i;
    }
    return std::nullopt;
}

void ExplorerWindow::selectAllThumbnails() {
    thumbSelection.selectAll(thumbFiles);
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::clearThumbSelection() {
    if (thumbSelection.empty()) return;
    thumbSelection.clear();
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::selectThumbnailIndex(const size_t newIndex, const bool scrollToShow, const SelectMode mode) {
    if (thumbFiles.empty()) return;
    thumbSelected = std::min(newIndex, thumbFiles.size() - 1);
    switch (mode) {
        case SelectMode::Only: thumbSelection.selectOnly(thumbFiles[thumbSelected]); break;
        case SelectMode::Toggle: thumbSelection.toggle(thumbFiles[thumbSelected]); break;
        case SelectMode::Range: thumbSelection.selectRange(thumbFiles, thumbSelected, false); break;
        case SelectMode::AddRange: thumbSelection.selectRange(thumbFiles, thumbSelected, true); break;
        case SelectMode::FocusOnly: break;
    }
    if (windowHost.isMetadataWindowOpen()) {
        refreshMetadataWindow();
    }
    if (scrollToShow) {
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
    } else if (isSelectedThumbRendering()) {
        // Bump newly selected unrendered tile to the front of the worker queue immediately.
        thumbQueueDirty = true;
    }
    thumbGridDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::handleThumbNavigation() {
    const SelectMode selectMode = std::exchange(pendingThumbExtend, false) ? SelectMode::Range : SelectMode::Only;
    if (!thumbnailMode) {
        pendingThumbMoveX = 0;
        pendingThumbMoveY = 0;
        pendingThumbPage = 0;
        pendingThumbHome = false;
        pendingThumbEnd = false;
        pendingThumbScrollDelta = 0.0;
        return;
    }
    const int fbW = active().viewportWidth;
    const int fbH = active().viewportHeight;
    const ThumbGridMetrics m = computeThumbMetrics(fbW, fbH);

    if (const double scrollDelta = std::exchange(pendingThumbScrollDelta, 0.0); scrollDelta != 0.0) {
        const double nextScroll = std::clamp(thumbScrollY + scrollDelta, 0.0, m.maxScrollY);
        if (nextScroll != thumbScrollY) {
            thumbScrollY = nextScroll;
            thumbQueueDirty = true;
            thumbGridDirty = true;
            needsRender = true;
        }
    }

    if (thumbFiles.empty()) {
        pendingThumbMoveX = 0;
        pendingThumbMoveY = 0;
        pendingThumbPage = 0;
        pendingThumbHome = false;
        pendingThumbEnd = false;
        return;
    }

    ptrdiff_t idx = static_cast<ptrdiff_t>(thumbSelected);
    const ptrdiff_t maxIdx = static_cast<ptrdiff_t>(thumbFiles.size()) - 1;
    bool moved = false;

    if (std::exchange(pendingThumbHome, false)) {
        idx = 0;
        moved = true;
    }
    if (std::exchange(pendingThumbEnd, false)) {
        idx = maxIdx;
        moved = true;
    }
    if (const int dx = std::exchange(pendingThumbMoveX, 0); dx != 0) {
        idx = std::clamp<ptrdiff_t>(idx + dx, 0, maxIdx);
        moved = true;
    }
    if (const int dy = std::exchange(pendingThumbMoveY, 0); dy != 0) {
        if (m.galleryMode && m.rows > 0) {
            const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
            const ThumbTileBox curBox = m.tileAt(static_cast<size_t>(idx), thumbLayout.cellSize, pad);
            const float targetCx = curBox.x + curBox.w * 0.5f;
            const int targetRow = std::clamp(curBox.row + dy, 0, m.rows - 1);
            size_t rStart = 0, rEnd = 0;
            m.rowRange(targetRow, thumbFiles.size(), rStart, rEnd);
            if (rEnd > rStart) {
                size_t bestIdx = rStart;
                float bestDist = 1e9f;
                for (size_t cand = rStart; cand < rEnd; cand++) {
                    const ThumbTileBox cb = m.tileAt(cand, thumbLayout.cellSize, pad);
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
    if (const int page = std::exchange(pendingThumbPage, 0); page != 0) {
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
        if (m.galleryMode && m.rows > 0) {
            const double targetScrollY = std::clamp(
                    thumbScrollY + static_cast<double>(page) * std::max(100.0, static_cast<double>(m.gridH) * 0.85),
                    0.0, m.maxScrollY);
            thumbScrollY = targetScrollY;
            int firstR = 0, lastR = -1;
            m.visibleRowRange(thumbScrollY, pad, firstR, lastR);
            size_t rStart = 0, rEnd = 0;
            m.rowRange(page > 0 ? lastR : firstR, thumbFiles.size(), rStart, rEnd);
            if (rEnd > rStart) {
                idx = static_cast<ptrdiff_t>(rStart);
            }
            selectThumbnailIndex(static_cast<size_t>(idx), false, selectMode);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            uiDirty = true;
            needsRender = true;
            moved = false;
        } else {
            const int pageRows = std::max(1, m.visibleRows);
            const int curRow = static_cast<int>(idx / static_cast<ptrdiff_t>(m.cols));
            const int curCol = static_cast<int>(idx % static_cast<ptrdiff_t>(m.cols));
            const int curTopRow = std::clamp(
                    static_cast<int>(std::floor((thumbScrollY + 0.5) / static_cast<double>(m.stepY))),
                    0, std::max(0, m.rows - 1));
            const int maxTopRow = std::max(0, m.rows - pageRows);
            const int nextTopRow = std::clamp(curTopRow + page * pageRows, 0, maxTopRow);
            const int nextRow = std::clamp(curRow + page * pageRows, 0, std::max(0, m.rows - 1));
            idx = std::clamp<ptrdiff_t>(
                    static_cast<ptrdiff_t>(nextRow) * m.cols + curCol, 0, maxIdx);

            // Advance the page viewport directly in whole-row steps so grid lines never shift.
            const double targetScrollY = std::clamp(
                    static_cast<double>(nextTopRow) * static_cast<double>(m.stepY), 0.0, m.maxScrollY);
            if (targetScrollY != thumbScrollY) {
                thumbScrollY = targetScrollY;
                thumbQueueDirty = true;
                thumbGridDirty = true;
                needsRender = true;
            }
            selectThumbnailIndex(static_cast<size_t>(idx), false, selectMode);
            ensureSelectedThumbVisible(fbW, fbH);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            needsRender = true;
            moved = false;
        }
    }
    if (moved) {
        selectThumbnailIndex(static_cast<size_t>(idx), true, selectMode);
    }
}

