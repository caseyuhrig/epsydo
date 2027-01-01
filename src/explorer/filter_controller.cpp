#include "explorer/filter_controller.hpp"
#include "explorer/explorer_window.hpp"
#include "core/settings.hpp"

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


void FilterController::copyStateFrom(const FilterController& src) {
    searchQuery = src.searchQuery;
    if (win_.controls.addressBar != nullptr && win_.controls.addressBar->searchBox != nullptr) {
        win_.controls.addressBar->searchBox->setText(searchQuery, /*notify=*/false);
    }
    favoritesOnly = src.favoritesOnly;
    filterType = src.filterType;
    filterOrient = src.filterOrient;
    filterColor = src.filterColor;
    similarReviewActive = src.similarReviewActive;
    similarGroupedPaths = src.similarGroupedPaths;
    similarGroupCount = src.similarGroupCount;
}

void FilterController::moveStateFrom(FilterController& src) {
    searchQuery = std::move(src.searchQuery);
    if (win_.controls.addressBar != nullptr && win_.controls.addressBar->searchBox != nullptr) {
        win_.controls.addressBar->searchBox->setText(searchQuery, /*notify=*/false);
    }
    favoritesOnly = src.favoritesOnly;
    filterType = src.filterType;
    filterOrient = src.filterOrient;
    filterColor = src.filterColor;
    similarReviewActive = src.similarReviewActive;
    similarGroupedPaths = std::move(src.similarGroupedPaths);
    similarGroupCount = src.similarGroupCount;
}

void FilterController::toggleFavoritesFilter() {
    if (!win_.thumbnailMode || win_.showingEmptyMessage) return;
    win_.favorites.reloadIfChanged();
    if (!favoritesOnly) {
        if (!win_.favorites.hasInFolder()) {
            win_.modals.showToast("No Favorites", "No favorited images in this folder.", ModalTone::Warning);
            return;
        }
        favoritesOnly = true;
        const std::filesystem::path focusPath = win_.thumbGrid.focusedPath();
        syncThumbFilesFromFolderIndex(
                focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
        win_.thumbScrollY = 0.0;
        win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
        win_.thumbQueueDirty = true;
        win_.thumbGridDirty = true;
        win_.uiDirty = true;
        win_.needsRender = true;
        if (favoritesOnly) {
            log("Favorites filter enabled: " + std::to_string(win_.thumbFiles.size()) + " items");
        }
    } else {
        favoritesOnly = false;
        const std::filesystem::path focusPath = win_.thumbGrid.focusedPath();
        syncThumbFilesFromFolderIndex(
                focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
        win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
        win_.thumbQueueDirty = true;
        win_.thumbGridDirty = true;
        win_.uiDirty = true;
        win_.needsRender = true;
    }
}

bool FilterController::filenameMatchesQuery(const std::filesystem::path& p, const std::string& lowerQuery) {
    if (lowerQuery.empty()) return true;
    std::string name = utf8FromPath(p.filename());
    for (char& ch : name) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return name.find(lowerQuery) != std::string::npos;
}

bool FilterController::isAnimatedCandidateExtension(const std::filesystem::path& p) {
    std::string ext = p.extension().string();
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return ext == ".gif" || ext == ".webp";
}

void FilterController::cancelAsyncJob() {
    if (asyncJob != nullptr) {
        asyncJob->cancel.store(true, std::memory_order_relaxed);
        asyncJob.reset();
    }
}

void FilterController::pollAsyncJob() {
    if (asyncJob == nullptr || win_.runtime == nullptr) return;
    std::vector<std::pair<std::string, uint16_t>> colors;
    std::vector<std::pair<std::string, float>> aspects;
    {
        const std::lock_guard<std::mutex> lock(asyncJob->mutex);
        colors.swap(asyncJob->colorResults);
        aspects.swap(asyncJob->aspectResults);
    }

    bool anyNew = false;
    for (const auto& [key, mask] : colors) {
        win_.runtime->mediaCache.setColorMask(key, mask);
        anyNew = true;
    }
    for (const auto& [key, ar] : aspects) {
        win_.runtime->mediaCache.setAspectRatio(key, ar);
        anyNew = true;
    }
    if (anyNew) {
        asyncJob->dirtySinceRefresh = true;
    }

    const bool finished = asyncJob->done.load(std::memory_order_acquire);
    const auto now = std::chrono::steady_clock::now();
    const bool dueRefresh = asyncJob->dirtySinceRefresh &&
            (finished || (now - asyncJob->lastRefresh) >= std::chrono::milliseconds(120));
    if (dueRefresh) {
        asyncJob->dirtySinceRefresh = false;
        asyncJob->lastRefresh = now;
        if (win_.thumbnailMode && (filterColor != 0 || filterOrient != ExplorerOrientationFilter::Any)) {
            applyAndRefresh(/*resetScroll=*/false);
        }
    }
    if (finished) {
        asyncJob.reset();
    }
}

void FilterController::ensureOrientationsCachedForFolder() {
    if (win_.runtime == nullptr) return;
    cancelAsyncJob();
    const std::vector<std::filesystem::path> imgs = win_.folderIndex.allFiles();
    std::vector<std::filesystem::path> missing;
    missing.reserve(imgs.size());
    for (const auto& p : imgs) {
        const std::string key = utf8FromPath(p);
        if (win_.runtime->mediaCache.aspectRatios.find(key) == win_.runtime->mediaCache.aspectRatios.end()) {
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
    asyncJob = std::move(job);
}

void FilterController::ensureColorMasksCachedForFolder() {
    if (win_.runtime == nullptr) return;
    cancelAsyncJob();
    const std::vector<std::filesystem::path> imgs = win_.folderIndex.allFiles();
    std::vector<std::filesystem::path> missing;
    missing.reserve(imgs.size());
    for (const auto& p : imgs) {
        const std::string key = utf8FromPath(p);
        if (win_.runtime->mediaCache.colorMasks.find(key) == win_.runtime->mediaCache.colorMasks.end()) {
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
    asyncJob = std::move(job);
}

void FilterController::applyAndRefresh(const bool resetScroll) {
    if (!win_.thumbnailMode) return;
    const std::filesystem::path focusPath = win_.thumbGrid.focusedPath();
    syncThumbFilesFromFolderIndex(
            focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
    if (resetScroll) win_.thumbScrollY = 0.0;
    win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
    win_.thumbQueueDirty = true;
    win_.thumbGridDirty = true;
    win_.uiDirty = true;
    win_.needsRender = true;
}

void FilterController::clearAll(const bool refresh) {
    cancelAsyncJob();
    UiSearchBox* sb = (win_.controls.addressBar != nullptr) ? win_.controls.addressBar->searchBox : nullptr;
    const bool wasSearchFocused = (sb != nullptr && sb->focused());
    const bool hadAny = !searchQuery.empty() || wasSearchFocused || favoritesOnly ||
            filterType != ExplorerFilterType::All ||
            filterOrient != ExplorerOrientationFilter::Any ||
            filterColor != 0 ||
            similarReviewActive;
    searchQuery.clear();
    if (sb != nullptr) {
        sb->clear(/*notify=*/false);
        if (wasSearchFocused) sb->clearFocus();
    }
    favoritesOnly = false;
    filterType = ExplorerFilterType::All;
    filterOrient = ExplorerOrientationFilter::Any;
    filterColor = 0;
    similarReviewActive = false;
    similarGroupedPaths.clear();
    similarGroupCount = 0;
    if (hadAny && refresh && win_.thumbnailMode) {
        applyAndRefresh(true);
    }
}

void FilterController::populateThumbMediaOverlays() {
    win_.thumbMediaOverlays.clear();
    win_.thumbMediaOverlays.resize(win_.thumbFiles.size());
    std::unordered_map<std::string, std::optional<std::string>> folderTitleDiskChecks;
    for (size_t newIdx = win_.thumbDirCount; newIdx < win_.thumbFiles.size(); newIdx++) {
        const media_art::ParsedMediaQuery q = media_art::interrogateVideoMedia(win_.thumbFiles[newIdx], /*isDirectory=*/false);
        if (!q.valid() || (q.kind != media_art::MediaQueryKind::TvEpisode &&
                           q.kind != media_art::MediaQueryKind::Movie)) {
            continue;
        }
        std::optional<std::string> officialTitle;
        if (win_.runtime != nullptr) {
            if (const auto tit = win_.runtime->mediaCache.mediaTitles.find(q.cacheKey);
                tit != win_.runtime->mediaCache.mediaTitles.end() && !tit->second.empty()) {
                officialTitle = tit->second;
            } else {
                auto [it, inserted] = folderTitleDiskChecks.emplace(q.cacheKey, std::nullopt);
                if (inserted) {
                    it->second = media_art::tryReadCachedMediaTitle(q.cacheKey);
                    if (it->second.has_value() && !it->second->empty()) {
                        win_.runtime->mediaCache.setMediaTitle(q.cacheKey, *it->second);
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
            win_.thumbMediaOverlays[newIdx] = std::move(info);
        }
    }
}

void FilterController::syncThumbFilesFromFolderIndex(
        const std::optional<std::filesystem::path>& focusPath,
        const size_t fallbackIndex) {
    win_.thumbGrid.stopVideoPreview();
    std::string lowerQuery = searchQuery;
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
        dirs = win_.folderIndex.allDirectories();
        files = win_.folderIndex.allNonDirectoryFiles();

        if (favoritesOnly) {
            win_.favorites.reloadIfChanged();
            std::vector<std::filesystem::path> filtered;
            filtered.reserve(files.size());
            for (auto& f : files) {
                if (win_.favorites.contains(f)) {
                    filtered.push_back(std::move(f));
                }
            }
            if (filtered.empty()) {
                favoritesOnly = false;
                win_.modals.showToast("Favorites Cleared", "No favorites remain in this folder.", ModalTone::Warning);
            } else {
                dirs.clear();
                files = std::move(filtered);
            }
        }

        if (filterType == ExplorerFilterType::Images) {
            dirs.clear();
            std::erase_if(files, [](const std::filesystem::path& f) {
                return !FolderIndex::isSupportedImageExtension(f);
            });
        } else if (filterType == ExplorerFilterType::Videos) {
            dirs.clear();
            std::erase_if(files, [](const std::filesystem::path& f) {
                return !file_utils::isVideoPath(f);
            });
        } else if (filterType == ExplorerFilterType::Animated) {
            dirs.clear();
            std::erase_if(files, [](const std::filesystem::path& f) {
                return !FolderIndex::isSupportedImageExtension(f) || !isAnimatedCandidateExtension(f);
            });
        } else if (filterType == ExplorerFilterType::Folders) {
            files.clear();
        }

        if (filterOrient != ExplorerOrientationFilter::Any && win_.runtime != nullptr) {
            dirs.clear();
            std::vector<std::filesystem::path> shaped;
            for (auto& f : files) {
                if (!FolderIndex::isSupportedImageExtension(f)) continue;
                const auto it = win_.runtime->mediaCache.aspectRatios.find(utf8FromPath(f));
                if (it == win_.runtime->mediaCache.aspectRatios.end()) continue;
                const float ar = it->second;
                const bool match =
                        (filterOrient == ExplorerOrientationFilter::Landscape && ar > 1.08f) ||
                        (filterOrient == ExplorerOrientationFilter::Portrait && ar < 0.92f) ||
                        (filterOrient == ExplorerOrientationFilter::Square && ar >= 0.92f && ar <= 1.08f);
                if (match) shaped.push_back(std::move(f));
            }
            files = std::move(shaped);
        }

        if (filterColor >= 1 && filterColor <= 9 && win_.runtime != nullptr) {
            dirs.clear();
            const uint16_t wantBit = static_cast<uint16_t>(1u << (filterColor - 1));
            std::vector<std::filesystem::path> colored;
            for (auto& f : files) {
                const auto it = win_.runtime->mediaCache.colorMasks.find(utf8FromPath(f));
                if (it != win_.runtime->mediaCache.colorMasks.end() && (it->second & wantBit) != 0) {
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
    const std::filesystem::path prevFocus = win_.thumbGrid.focusedPath();

    std::vector<std::filesystem::path> combined;
    combined.reserve(dirs.size() + files.size());
    for (auto& d : dirs) combined.push_back(std::move(d));
    for (auto& f : files) combined.push_back(std::move(f));

    if (combined != win_.thumbFiles || newDirCount != win_.thumbDirCount) {
        // Keep all 1022 GPU thumbnail slots warm across tabs & folder navigation (path-keyed LRU)
        // so switching back and forth between tabs or Back/Forward is 0ms with zero redraw.
        std::unordered_map<std::string, uint32_t> pathToSlot;
        pathToSlot.reserve(256);
        for (uint32_t i = 0; i < THUMB_DYNAMIC_SLOTS; i++) {
            if (win_.thumbGpuSlots[i].occupied && !win_.thumbGpuSlots[i].pathKey.empty()) {
                pathToSlot[win_.thumbGpuSlots[i].pathKey] = i;
            }
        }
        std::unordered_set<std::string> failedPaths;
        failedPaths.reserve(win_.thumbFailedIndices.size());
        for (const size_t oldIdx : win_.thumbFailedIndices) {
            if (oldIdx < win_.thumbFiles.size()) {
                failedPaths.insert(utf8FromPath(win_.thumbFiles[oldIdx]));
            }
        }

        win_.thumbFolderGen++;
        win_.thumbFiles = std::move(combined);
        win_.thumbFilenamesUtf8.clear();
        win_.thumbDirCount = newDirCount;
        win_.thumbFileToSlot.clear();
        win_.thumbFailedIndices.clear();
        populateThumbMediaOverlays();

        for (size_t newIdx = 0; newIdx < win_.thumbFiles.size(); newIdx++) {
            const std::string key = utf8FromPath(win_.thumbFiles[newIdx]);
            if (const auto it = pathToSlot.find(key); it != pathToSlot.end()) {
                const uint32_t slotIdx = it->second;
                ThumbGpuSlot& gs = win_.thumbGpuSlots[slotIdx];
                bool stale = false;
                if (!win_.isThumbDirectory(newIdx) && gs.fileStamp.valid) {
                    const file_utils::FileStamp curStamp = file_utils::readFileStamp(win_.thumbFiles[newIdx]);
                    if (!curStamp.valid || curStamp != gs.fileStamp) {
                        stale = true;
                    }
                }
                if (stale) {
                    if (win_.runtime != nullptr && !gs.pathKey.empty()) {
                        win_.runtime->mediaCache.erasePath(gs.pathKey);
                    }
                    gs.occupied = false;
                    gs.packedQuadrant = false;
                    gs.fromMediaArt = false;
                    gs.isMoviePoster = false;
                    gs.fileStamp = {};
                    gs.pathKey.clear();
                } else {
                    gs.folderGeneration = win_.thumbFolderGen;
                    gs.fileIndex = newIdx;
                    gs.lastUsedTick = ++win_.thumbLruTick;
                    win_.thumbFileToSlot[newIdx] = slotIdx;
                }
            }
            if (failedPaths.find(key) != failedPaths.end()) {
                win_.thumbFailedIndices.insert(newIdx);
            }
        }
        win_.thumbCache.setFolder(win_.thumbFolderGen, win_.thumbFiles);
        win_.nav.scheduleMediaArtForCurrentFolder();
        win_.thumbGrid.populateAspectRatios(/*probeUncachedImages=*/win_.thumbGalleryMode);
    }

    size_t nextSel = fallbackIndex;
    bool foundFocus = false;
    if (focusPath.has_value() && !focusPath->empty()) {
        for (size_t i = 0; i < win_.thumbFiles.size(); i++) {
            if (pathsEqual(win_.thumbFiles[i], *focusPath)) {
                nextSel = i;
                foundFocus = true;
                break;
            }
        }
    }
    win_.thumbSelected = win_.thumbFiles.empty() ? 0 : std::min(nextSel, win_.thumbFiles.size() - 1);

    // Keep what is still here selected. Select the focused item instead if the caller moved the focus to it
    // (a new or renamed file, say), or if everything that was selected is gone.
    const std::filesystem::path focus = win_.thumbGrid.focusedPath();
    const bool focusMoved = focus != prevFocus;
    const bool hadSelection = !win_.thumbSelection.empty();
    win_.thumbSelection.keepOnly(win_.thumbFiles);
    if (focus.empty()) {
        win_.thumbSelection.clear();
    } else if ((foundFocus && focusMoved) || (win_.thumbSelection.empty() && (hadSelection || focusMoved))) {
        win_.thumbSelection.selectOnly(focus);
    }
    if (const std::optional<size_t> selected = win_.thumbGrid.activeIndex(); focusMoved && selected.has_value()) {
        win_.thumbSelected = *selected;  // The old focus is gone, so move to something that is still selected.
    }
    win_.updateWindowTitle(win_.activeFolderPath());
}

void FilterController::applySortOrder(const FolderSortOrder order, const std::optional<bool> ascending) {
    const bool targetAsc = ascending.has_value()
            ? *ascending
            : (order != win_.folderIndex.sortOrder() ? defaultSortAscending(order) : win_.folderIndex.sortAscending());
    if (win_.folderIndex.sortOrder() == order && win_.folderIndex.sortAscending() == targetAsc) return;
    const std::filesystem::path prevItemPath = win_.thumbGrid.focusedPath();
    const std::filesystem::path focusImgPath = win_.activeContextFilePath();
    const std::optional<std::filesystem::path> focusImg =
            focusImgPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusImgPath);
    win_.folderIndex.setSortOrder(order, focusImg, targetAsc);
    win_.prefetcher.requestNeighbors();
    if (win_.thumbnailMode) {
        const std::optional<std::filesystem::path> thumbFocus =
                prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
        syncThumbFilesFromFolderIndex(thumbFocus, win_.thumbSelected);
        win_.thumbGrid.ensureSelectedVisible(win_.active().viewportWidth, win_.active().viewportHeight);
        win_.thumbQueueDirty = true;
        win_.thumbGridDirty = true;
        win_.uiDirty = true;
        win_.needsRender = true;
    }
    const int savedSort = (order == FolderSortOrder::Name) ? 1 : 0;
    win_.nav.updateFolderSettings([savedSort, targetAsc](AppSettings& s) {
        s.sortOrder = savedSort;
        s.sortAscending = targetAsc;
    });
    log(std::string("Sort order: ")
            + (order == FolderSortOrder::LastModified ? "Last Modified" : "Name")
            + (targetAsc ? " (Ascending)" : " (Descending)"));
}

void FilterController::applySortDirection(const bool ascending) {
    applySortOrder(win_.folderIndex.sortOrder(), ascending);
}

void FilterController::cycleSortOrder() {
    const FolderSortOrder next = (win_.folderIndex.sortOrder() == FolderSortOrder::LastModified)
            ? FolderSortOrder::Name
            : FolderSortOrder::LastModified;
    applySortOrder(next);
}

