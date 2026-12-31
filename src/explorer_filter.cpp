#include "explorer_window.hpp"
#include "settings.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

// =============================================================================
// Instant search, async orientation/color filters, media overlays & folder sort
// =============================================================================

void ExplorerWindow::toggleFavoritesFilter() {
    if (!thumbnailMode || showingEmptyMessage) return;
    reloadFavoritesIfChanged();
    if (!thumbFavoritesOnly) {
        if (!hasFavoritesInFolder()) {
            showToast("No Favorites", "No favorited images in this folder.", ModalTone::Warning);
            return;
        }
        thumbFavoritesOnly = true;
        const std::filesystem::path focusPath = focusedThumbPath();
        syncThumbFilesFromFolderIndex(
                focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
        thumbScrollY = 0.0;
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        uiDirty = true;
        needsRender = true;
        if (thumbFavoritesOnly) {
            log("Favorites filter enabled: " + std::to_string(thumbFiles.size()) + " items");
        }
    } else {
        thumbFavoritesOnly = false;
        const std::filesystem::path focusPath = focusedThumbPath();
        syncThumbFilesFromFolderIndex(
                focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        needsRender = true;
    }
}

bool ExplorerWindow::filenameMatchesQuery(const std::filesystem::path& p, const std::string& lowerQuery) {
    if (lowerQuery.empty()) return true;
    std::string name = utf8FromPath(p.filename());
    for (char& ch : name) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return name.find(lowerQuery) != std::string::npos;
}

bool ExplorerWindow::isAnimatedCandidateExtension(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return ext == ".gif" || ext == ".webp";
}

void ExplorerWindow::cancelAsyncFilterJob() {
    if (asyncFilterJob != nullptr) {
        asyncFilterJob->cancel.store(true, std::memory_order_relaxed);
        asyncFilterJob.reset();
    }
}

void ExplorerWindow::pollAsyncFilterJob() {
    if (asyncFilterJob == nullptr || shared == nullptr) return;
    std::vector<std::pair<std::string, uint16_t>> colors;
    std::vector<std::pair<std::string, float>> aspects;
    {
        const std::lock_guard<std::mutex> lock(asyncFilterJob->mutex);
        colors.swap(asyncFilterJob->colorResults);
        aspects.swap(asyncFilterJob->aspectResults);
    }

    bool anyNew = false;
    for (const auto& [key, mask] : colors) {
        shared->cacheColorMask(key, mask);
        anyNew = true;
    }
    for (const auto& [key, ar] : aspects) {
        shared->cacheAspectRatio(key, ar);
        anyNew = true;
    }
    if (anyNew) {
        asyncFilterJob->dirtySinceRefresh = true;
    }

    const bool finished = asyncFilterJob->done.load(std::memory_order_acquire);
    const auto now = std::chrono::steady_clock::now();
    const bool dueRefresh = asyncFilterJob->dirtySinceRefresh &&
            (finished || (now - asyncFilterJob->lastRefresh) >= std::chrono::milliseconds(120));
    if (dueRefresh) {
        asyncFilterJob->dirtySinceRefresh = false;
        asyncFilterJob->lastRefresh = now;
        if (thumbnailMode && (thumbFilterColor != 0 || thumbFilterOrient != ExplorerOrientationFilter::Any)) {
            applyActiveFiltersAndRefresh(/*resetScroll=*/false);
        }
    }
    if (finished) {
        asyncFilterJob.reset();
    }
}

void ExplorerWindow::ensureOrientationsCachedForFolder() {
    if (shared == nullptr) return;
    cancelAsyncFilterJob();
    const std::vector<std::filesystem::path> imgs = folderIndex.allFiles();
    std::vector<std::filesystem::path> missing;
    missing.reserve(imgs.size());
    for (const auto& p : imgs) {
        const std::string key = utf8FromPath(p);
        if (shared->aspectRatioCache.find(key) == shared->aspectRatioCache.end()) {
            missing.push_back(p);
        }
    }
    if (missing.empty()) return;

    auto job = std::make_unique<AsyncFilterJob>();
    job->lastRefresh = std::chrono::steady_clock::now();
    AsyncFilterJob* raw = job.get();
    job->worker = std::thread([raw, files = std::move(missing)]() {
        platform::setCurrentThreadLowPriority();
        for (const auto& p : files) {
            if (raw->cancel.load(std::memory_order_relaxed)) break;
            int w = 0, h = 0, ch = 0;
            if (probeImageDimensions(p, w, h, ch) && w > 0 && h > 0) {
                const float ar = std::clamp(
                        static_cast<float>(w) / static_cast<float>(h), 0.45f, 2.8f);
                const std::lock_guard<std::mutex> lock(raw->mutex);
                raw->aspectResults.emplace_back(utf8FromPath(p), ar);
            }
        }
        raw->done.store(true, std::memory_order_release);
    });
    asyncFilterJob = std::move(job);
}

void ExplorerWindow::ensureColorMasksCachedForFolder() {
    if (shared == nullptr) return;
    cancelAsyncFilterJob();
    const std::vector<std::filesystem::path> imgs = folderIndex.allFiles();
    std::vector<std::filesystem::path> missing;
    missing.reserve(imgs.size());
    for (const auto& p : imgs) {
        const std::string key = utf8FromPath(p);
        if (shared->colorMaskCache.find(key) == shared->colorMaskCache.end()) {
            missing.push_back(p);
        }
    }
    if (missing.empty()) return;

    auto job = std::make_unique<AsyncFilterJob>();
    job->lastRefresh = std::chrono::steady_clock::now();
    AsyncFilterJob* raw = job.get();
    job->worker = std::thread([raw, files = std::move(missing)]() {
        platform::setCurrentThreadLowPriority();
        for (const auto& p : files) {
            if (raw->cancel.load(std::memory_order_relaxed)) break;
            LoadedImage img;
            const std::filesystem::path tp = ThumbCache::cachePathFor(p);
            if (ThumbGenerator::isThumbCacheFresh(tp, p)) {
                img = decodeImageFile(tp);
            }
            if (img.pixels == nullptr) {
                if (raw->cancel.load(std::memory_order_relaxed)) break;
                img = decodeImageFile(p);
            }
            if (img.pixels != nullptr && img.width > 0 && img.height > 0) {
                const uint16_t mask = computeDominantColorMask(img.pixels, img.width, img.height);
                const std::lock_guard<std::mutex> lock(raw->mutex);
                raw->colorResults.emplace_back(utf8FromPath(p), mask);
            }
        }
        raw->done.store(true, std::memory_order_release);
    });
    asyncFilterJob = std::move(job);
}

void ExplorerWindow::applyActiveFiltersAndRefresh(const bool resetScroll) {
    if (!thumbnailMode) return;
    const std::filesystem::path focusPath = focusedThumbPath();
    syncThumbFilesFromFolderIndex(
            focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
    if (resetScroll) thumbScrollY = 0.0;
    ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
    thumbQueueDirty = true;
    thumbGridDirty = true;
    starDirty = true;
    uiDirty = true;
    needsRender = true;
}

void ExplorerWindow::clearAllFilters(const bool refresh) {
    cancelAsyncFilterJob();
    const bool hadAny = !searchInput.text.empty() || searchFocused || thumbFavoritesOnly ||
            thumbFilterType != ExplorerFilterType::All ||
            thumbFilterOrient != ExplorerOrientationFilter::Any ||
            thumbFilterColor != 0 ||
            similarReviewActive;
    searchInput.text.clear();
    searchInput.caretByte = 0;
    searchInput.selAnchorByte = 0;
    searchFocused = false;
    searchDragSelecting = false;
    thumbFavoritesOnly = false;
    thumbFilterType = ExplorerFilterType::All;
    thumbFilterOrient = ExplorerOrientationFilter::Any;
    thumbFilterColor = 0;
    similarReviewActive = false;
    similarGroupedPaths.clear();
    similarGroupCount = 0;
    if (hadAny && refresh && thumbnailMode) {
        applyActiveFiltersAndRefresh(true);
    }
}

void ExplorerWindow::populateThumbMediaOverlays() {
    thumbMediaOverlays.clear();
    thumbMediaOverlays.resize(thumbFiles.size());
    std::unordered_map<std::string, std::optional<std::string>> folderTitleDiskChecks;
    for (size_t newIdx = thumbDirCount; newIdx < thumbFiles.size(); newIdx++) {
        const media_art::ParsedMediaQuery q = media_art::interrogateVideoMedia(thumbFiles[newIdx], /*isDirectory=*/false);
        if (!q.valid() || (q.kind != media_art::MediaQueryKind::TvEpisode &&
                           q.kind != media_art::MediaQueryKind::Movie)) {
            continue;
        }
        std::optional<std::string> officialTitle;
        if (shared != nullptr) {
            if (const auto tit = shared->mediaTitleCache.find(q.cacheKey);
                tit != shared->mediaTitleCache.end() && !tit->second.empty()) {
                officialTitle = tit->second;
            } else {
                auto [it, inserted] = folderTitleDiskChecks.emplace(q.cacheKey, std::nullopt);
                if (inserted) {
                    it->second = media_art::tryReadCachedMediaTitle(q.cacheKey);
                    if (it->second.has_value() && !it->second->empty()) {
                        shared->cacheMediaTitle(q.cacheKey, *it->second);
                    }
                }
                officialTitle = it->second;
            }
        }
        if (q.kind == media_art::MediaQueryKind::Movie && !q.year.has_value() && !officialTitle.has_value()) {
            continue;
        }
        media_art::MediaOverlayInfo info;
        info.kind = q.kind;
        info.cacheKey = q.cacheKey;
        info.year = q.year;
        info.season = q.season;
        info.episode = q.episode;
        info.title = officialTitle.has_value() ? *officialTitle : media_art::formatDisplayTitle(q.title);
        if (!info.title.empty()) {
            thumbMediaOverlays[newIdx] = std::move(info);
        }
    }
}

void ExplorerWindow::syncThumbFilesFromFolderIndex(
        const std::optional<std::filesystem::path>& focusPath,
        const size_t fallbackIndex) {
    stopVideoPreview();
    std::string lowerQuery = searchInput.text;
    for (char& ch : lowerQuery) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }

    std::vector<std::filesystem::path> dirs;
    std::vector<std::filesystem::path> files;

    if (similarReviewActive) {
        std::error_code ec;
        for (const auto& p : similarGroupedPaths) {
            if (std::filesystem::exists(p, ec) && !ec && filenameMatchesQuery(p, lowerQuery)) {
                files.push_back(p);
            }
            ec.clear();
        }
    } else {
        dirs = folderIndex.allDirectories();
        files = folderIndex.allNonDirectoryFiles();

        if (thumbFavoritesOnly) {
            reloadFavoritesIfChanged();
            std::vector<std::filesystem::path> filtered;
            filtered.reserve(files.size());
            for (auto& f : files) {
                if (favorites.contains(f)) {
                    filtered.push_back(std::move(f));
                }
            }
            if (filtered.empty()) {
                thumbFavoritesOnly = false;
                showToast("Favorites Cleared", "No favorites remain in this folder.", ModalTone::Warning);
            } else {
                dirs.clear();
                files = std::move(filtered);
            }
        }

        if (thumbFilterType == ExplorerFilterType::Images) {
            dirs.clear();
            std::erase_if(files, [](const std::filesystem::path& f) {
                return !FolderIndex::isSupportedImageExtension(f);
            });
        } else if (thumbFilterType == ExplorerFilterType::Videos) {
            dirs.clear();
            std::erase_if(files, [](const std::filesystem::path& f) {
                return !isSupportedVideoExtension(f);
            });
        } else if (thumbFilterType == ExplorerFilterType::Animated) {
            dirs.clear();
            std::erase_if(files, [](const std::filesystem::path& f) {
                return !FolderIndex::isSupportedImageExtension(f) || !isAnimatedCandidateExtension(f);
            });
        } else if (thumbFilterType == ExplorerFilterType::Folders) {
            files.clear();
        }

        if (thumbFilterOrient != ExplorerOrientationFilter::Any && shared != nullptr) {
            dirs.clear();
            std::vector<std::filesystem::path> shaped;
            for (auto& f : files) {
                if (!FolderIndex::isSupportedImageExtension(f)) continue;
                const auto it = shared->aspectRatioCache.find(utf8FromPath(f));
                if (it == shared->aspectRatioCache.end()) continue;
                const float ar = it->second;
                const bool match =
                        (thumbFilterOrient == ExplorerOrientationFilter::Landscape && ar > 1.08f) ||
                        (thumbFilterOrient == ExplorerOrientationFilter::Portrait && ar < 0.92f) ||
                        (thumbFilterOrient == ExplorerOrientationFilter::Square && ar >= 0.92f && ar <= 1.08f);
                if (match) shaped.push_back(std::move(f));
            }
            files = std::move(shaped);
        }

        if (thumbFilterColor >= 1 && thumbFilterColor <= 9 && shared != nullptr) {
            dirs.clear();
            const uint16_t wantBit = static_cast<uint16_t>(1u << (thumbFilterColor - 1));
            std::vector<std::filesystem::path> colored;
            for (auto& f : files) {
                const auto it = shared->colorMaskCache.find(utf8FromPath(f));
                if (it != shared->colorMaskCache.end() && (it->second & wantBit) != 0) {
                    colored.push_back(std::move(f));
                }
            }
            files = std::move(colored);
        }

        if (!lowerQuery.empty()) {
            auto filterByName = [&](std::vector<std::filesystem::path>& vec) {
                std::vector<std::filesystem::path> out;
                out.reserve(vec.size());
                for (auto& p : vec) {
                    if (filenameMatchesQuery(p, lowerQuery)) out.push_back(std::move(p));
                }
                vec = std::move(out);
            };
            filterByName(dirs);
            filterByName(files);
        }
    }
    const size_t newDirCount = dirs.size();
    const std::filesystem::path prevFocus = focusedThumbPath();

    std::vector<std::filesystem::path> combined;
    combined.reserve(dirs.size() + files.size());
    for (auto& d : dirs) combined.push_back(std::move(d));
    for (auto& f : files) combined.push_back(std::move(f));

    if (combined != thumbFiles || newDirCount != thumbDirCount) {
        // Keep all 1022 GPU thumbnail slots warm across tabs & folder navigation (path-keyed LRU)
        // so switching back and forth between tabs or Back/Forward is 0ms with zero redraw.
        std::unordered_map<std::string, uint32_t> pathToSlot;
        pathToSlot.reserve(256);
        for (uint32_t i = 0; i < THUMB_DYNAMIC_SLOTS; i++) {
            if (thumbGpuSlots[i].occupied && !thumbGpuSlots[i].pathKey.empty()) {
                pathToSlot[thumbGpuSlots[i].pathKey] = i;
            }
        }
        std::unordered_set<std::string> failedPaths;
        failedPaths.reserve(thumbFailedIndices.size());
        for (const size_t oldIdx : thumbFailedIndices) {
            if (oldIdx < thumbFiles.size()) {
                failedPaths.insert(utf8FromPath(thumbFiles[oldIdx]));
            }
        }

        thumbFolderGen++;
        thumbFiles = std::move(combined);
        thumbFilenamesUtf8.clear();
        thumbDirCount = newDirCount;
        thumbFileToSlot.clear();
        thumbFailedIndices.clear();
        populateThumbMediaOverlays();

        for (size_t newIdx = 0; newIdx < thumbFiles.size(); newIdx++) {
            const std::string key = utf8FromPath(thumbFiles[newIdx]);
            if (const auto it = pathToSlot.find(key); it != pathToSlot.end()) {
                const uint32_t slotIdx = it->second;
                ThumbGpuSlot& gs = thumbGpuSlots[slotIdx];
                bool stale = false;
                if (!isThumbDirectory(newIdx) && gs.fileStamp.valid) {
                    const file_utils::FileStamp curStamp = file_utils::readFileStamp(thumbFiles[newIdx]);
                    if (!curStamp.valid || curStamp != gs.fileStamp) {
                        stale = true;
                    }
                }
                if (stale) {
                    if (shared != nullptr && !gs.pathKey.empty()) {
                        shared->aspectRatioCache.erase(gs.pathKey);
                        shared->colorMaskCache.erase(gs.pathKey);
                    }
                    gs.occupied = false;
                    gs.packedQuadrant = false;
                    gs.fromMediaArt = false;
                    gs.isMoviePoster = false;
                    gs.fileStamp = {};
                    gs.pathKey.clear();
                } else {
                    gs.folderGeneration = thumbFolderGen;
                    gs.fileIndex = newIdx;
                    gs.lastUsedTick = ++thumbLruTick;
                    thumbFileToSlot[newIdx] = slotIdx;
                }
            }
            if (failedPaths.find(key) != failedPaths.end()) {
                thumbFailedIndices.insert(newIdx);
            }
        }
        thumbCache.setFolder(thumbFolderGen, thumbFiles);
        scheduleMediaArtForCurrentFolder();
        populateThumbAspectRatios(/*probeUncachedImages=*/thumbGalleryMode);
    }

    size_t nextSel = fallbackIndex;
    bool foundFocus = false;
    if (focusPath.has_value() && !focusPath->empty()) {
        for (size_t i = 0; i < thumbFiles.size(); i++) {
            if (pathsEqual(thumbFiles[i], *focusPath)) {
                nextSel = i;
                foundFocus = true;
                break;
            }
        }
    }
    thumbSelected = thumbFiles.empty() ? 0 : std::min(nextSel, thumbFiles.size() - 1);

    // Keep what is still here selected. Select the focused item instead if the caller moved the focus to it
    // (a new or renamed file, say), or if everything that was selected is gone.
    const std::filesystem::path focus = focusedThumbPath();
    const bool focusMoved = focus != prevFocus;
    const bool hadSelection = !thumbSelection.empty();
    thumbSelection.keepOnly(thumbFiles);
    if (focus.empty()) {
        thumbSelection.clear();
    } else if ((foundFocus && focusMoved) || (thumbSelection.empty() && (hadSelection || focusMoved))) {
        thumbSelection.selectOnly(focus);
    }
    if (const std::optional<size_t> selected = activeThumbIndex(); focusMoved && selected.has_value()) {
        thumbSelected = *selected;  // The old focus is gone, so move to something that is still selected.
    }
    updateWindowTitle(activeFolderPath());
}

void ExplorerWindow::applySortOrder(const FolderSortOrder order, const std::optional<bool> ascending) {
    const bool targetAsc = ascending.has_value()
            ? *ascending
            : (order != folderIndex.sortOrder() ? defaultSortAscending(order) : folderIndex.sortAscending());
    if (folderIndex.sortOrder() == order && folderIndex.sortAscending() == targetAsc) return;
    const std::filesystem::path prevItemPath = focusedThumbPath();
    const std::filesystem::path focusImgPath = activeContextFilePath();
    const std::optional<std::filesystem::path> focusImg =
            focusImgPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusImgPath);
    folderIndex.setSortOrder(order, focusImg, targetAsc);
    prefetcher.requestNeighbors();
    if (thumbnailMode) {
        const std::optional<std::filesystem::path> thumbFocus =
                prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
        syncThumbFilesFromFolderIndex(thumbFocus, thumbSelected);
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        uiDirty = true;
        needsRender = true;
    }
    const int savedSort = (order == FolderSortOrder::Name) ? 1 : 0;
    updateFolderSettings([savedSort, targetAsc](AppSettings& s) {
        s.sortOrder = savedSort;
        s.sortAscending = targetAsc;
    });
    log(std::string("Sort order: ")
            + (order == FolderSortOrder::LastModified ? "Last Modified" : "Name")
            + (targetAsc ? " (Ascending)" : " (Descending)"));
}

void ExplorerWindow::applySortDirection(const bool ascending) {
    applySortOrder(folderIndex.sortOrder(), ascending);
}

void ExplorerWindow::cycleSortOrder() {
    const FolderSortOrder next = (folderIndex.sortOrder() == FolderSortOrder::LastModified)
            ? FolderSortOrder::Name
            : FolderSortOrder::LastModified;
    applySortOrder(next);
}

