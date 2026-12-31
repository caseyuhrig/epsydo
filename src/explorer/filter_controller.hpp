#pragma once

#include "explorer/explorer_types.hpp"
#include "core/folder_index.hpp"
#include "ui/ui_text_input.hpp"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct ExplorerWindow;

// Owns Explorer search, type/orientation/color/favorites/similarity filters,
// sorting, and background filter-probing state for an ExplorerWindow.
class FilterController {
public:
    explicit FilterController(ExplorerWindow& win) : win_(win) {}

    ExplorerFilterType filterType = ExplorerFilterType::All;
    ExplorerOrientationFilter filterOrient = ExplorerOrientationFilter::Any;
    int filterColor = 0;  // 0 = Any, 1..9 = swatch index
    bool favoritesOnly = false;
    UiTextInput searchInput;
    bool searchFocused = false;
    bool searchDragSelecting = false;
    bool ignoreNextSearchSlash = false;
    std::chrono::steady_clock::time_point searchCaretEpoch{};
    bool lastSearchCaretVisible = true;
    bool similarReviewActive = false;
    std::vector<std::filesystem::path> similarGroupedPaths;
    size_t similarGroupCount = 0;

    struct AsyncFilterJob {
        std::atomic<bool> cancel{false};
        std::atomic<bool> done{false};
        std::mutex mutex;
        std::vector<std::pair<std::string, uint16_t>> colorResults;
        std::vector<std::pair<std::string, float>> aspectResults;
        std::thread worker;
        std::chrono::steady_clock::time_point lastRefresh{};
        bool dirtySinceRefresh = false;

        ~AsyncFilterJob() {
            cancel.store(true, std::memory_order_relaxed);
            if (worker.joinable()) worker.join();
        }
    };
    std::unique_ptr<AsyncFilterJob> asyncJob;

    bool hasAsyncJob() const { return asyncJob != nullptr; }
    bool hasActiveFilter() const {
        return !searchInput.text.empty() ||
               favoritesOnly ||
               filterType != ExplorerFilterType::All ||
               filterOrient != ExplorerOrientationFilter::Any ||
               filterColor != 0 ||
               similarReviewActive;
    }

    void copyStateFrom(const FilterController& src);
    void moveStateFrom(FilterController& src);

    void toggleFavoritesFilter();
    static bool filenameMatchesQuery(const std::filesystem::path& p, const std::string& lowerQuery);
    static bool isAnimatedCandidateExtension(const std::filesystem::path& p);
    void cancelAsyncJob();
    void pollAsyncJob();
    void ensureOrientationsCachedForFolder();
    void ensureColorMasksCachedForFolder();
    void applyAndRefresh(bool resetScroll = true);
    void clearAll(bool refresh = true);
    void populateThumbMediaOverlays();
    void syncThumbFilesFromFolderIndex(
            const std::optional<std::filesystem::path>& focusPath = std::nullopt,
            size_t fallbackIndex = 0);
    void applySortOrder(FolderSortOrder order, std::optional<bool> ascending = std::nullopt);
    void applySortDirection(bool ascending);
    void cycleSortOrder();

private:
    ExplorerWindow& win_;
};
