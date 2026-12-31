#pragma once

#include "platform/platform.hpp"
#include "media/thumb_generator.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

enum class MediaArtMode {
    LandscapeCard,  // Default: 16:9 widescreen card (titled backdrop -> backdrop+logo -> blurred backdrop+poster; or episode still)
    MoviePoster,    // Override: vertical movie/show poster (embedded, local sidecar, or online)
};

namespace media_art {

enum class MediaQueryKind {
    None,
    Movie,
    TvShow,
    TvEpisode,
};

struct ParsedMediaQuery {
    MediaQueryKind kind = MediaQueryKind::None;
    std::string title;
    std::optional<int> year;
    std::optional<int> season;
    std::optional<int> episode;
    std::string cacheKey;  // Stable lowercase key for show/movie deduplication & index lookup

    bool valid() const { return kind != MediaQueryKind::None && !title.empty() && !cacheKey.empty(); }
};

struct MediaOverlayInfo {
    MediaQueryKind kind = MediaQueryKind::None;
    std::string title;
    std::string cacheKey;
    std::optional<int> year;
    std::optional<int> season;
    std::optional<int> episode;

    bool valid() const { return kind != MediaQueryKind::None && !title.empty(); }
};

// Interrogates a video file path (and optional probed display aspect ratio) to determine
// whether it is positively a Movie (requires both title and release year, never guessed from
// resolution tags or file size) or TV Episode (explicit SxxExx / NxNN / Show/Season X layout).
// Returns an invalid query if the file cannot be positively identified, so personal/work clips
// never trigger online artwork lookups.
ParsedMediaQuery interrogateVideoMedia(
        const std::filesystem::path& path,
        bool isDirectory,
        float videoAspectRatio = 0.0f);

// Convenience wrapper delegating to interrogateVideoMedia(path, isDirectory, 0.0f).
ParsedMediaQuery parseMediaTitle(const std::filesystem::path& path, bool isDirectory);

// Formats a parsed media title into clean Title Case (preserving mixed-case titles like
// "VisionQuest", acronyms like "CSI"/"FBI", and lowercasing minor words unless first/last).
std::string formatDisplayTitle(const std::string& rawTitle);

// Strips trailing service disambiguation suffixes like " (2026 film)", " (film)", " (TV series)",
// or trailing " (2026)" from official service titles so overlay headings stay clean.
std::string cleanServiceTitleForDisplay(const std::string& rawTitle);

// Reads the official service-cased title cached in ~/.epsydo/media/index/<hash>.json, if any.
std::optional<std::string> tryReadCachedMediaTitle(const std::string& cacheKey);

// Resolves media overlay metadata (title + season/episode for TV, or year for movies) for video files only.
// Returns std::nullopt for directories, non-video files, and personal clips without a year or cached match.
std::optional<MediaOverlayInfo> resolveMediaOverlayInfo(
        const std::filesystem::path& path,
        bool isDirectory,
        bool checkDiskCache = true);

// Composes a 16:9 widescreen card (default 512x288) from a backdrop and transparent title logo
// with a subtle dark bottom vignette and logo drop shadow.
std::vector<uint8_t> composeLandscapeCardWithLogo(
        const uint8_t* backdropRgba, int backdropW, int backdropH,
        const uint8_t* logoRgba, int logoW, int logoH,
        int outW = 512, int outH = 288);

// Composes a 16:9 widescreen card (default 512x288) by blurring and darkening the backdrop
// (or the poster itself if backdropRgba is null) and framing the sharp poster cleanly on top.
std::vector<uint8_t> composeLandscapeCardFromPoster(
        const uint8_t* backdropRgba, int backdropW, int backdropH,
        const uint8_t* posterRgba, int posterW, int posterH,
        int outW = 512, int outH = 288);

// Composes a crisp scene/episode thumbnail with a rectangular mini-poster overlaid cleanly in
// the top-left corner at 2/3 the thumbnail height with a soft drop shadow.
std::vector<uint8_t> composeSceneWithCornerPoster(
        const uint8_t* sceneRgba, int sceneW, int sceneH,
        const uint8_t* posterRgba, int posterW, int posterH,
        int outW = 512, int outH = 288);

// Fast local-only check (zero network):
//   1. Checks ~/.epsydo/media/ disk cache for an already-fetched card/poster/episode still.
//   2. Checks local sidecar files (landscape/fanart/backdrop/poster/folder/cover) next to the file/folder.
//   3. For video files, optionally checks container-embedded cover art (MP4 covr / MKV attachments).
platform::RgbaBitmap tryLoadLocalOrCachedMediaArt(
        const std::filesystem::path& path,
        bool isDirectory,
        MediaArtMode mode,
        int maxDim,
        bool checkEmbeddedCoverArt = true,
        const std::function<bool()>& isCancelled = {},
        bool* outIsMoviePoster = nullptr,
        bool allowOnlineCache = true);

// Fast zero-network, zero-FFmpeg lookup of already-cached media artwork for a video file
// (used by folder collages to reuse crisp cached episode stills/scenes/posters without probing videos).
platform::RgbaBitmap tryLoadCachedMediaArtForFolderPreview(
        const std::filesystem::path& path,
        MediaArtMode mode,
        int maxDim);

// Returns the root directory for downloaded media metadata and artwork (~/.epsydo/media).
std::filesystem::path mediaCacheRootDir();

struct MediaArtJobItem {
    size_t fileIndex = 0;
    std::filesystem::path path;
    bool isDirectory = false;
};

struct CompletedMediaArt {
    uint64_t windowId = 0;
    MediaArtMode mode = MediaArtMode::LandscapeCard;
    CompletedThumb thumb;
};

// Non-blocking background worker service (shared across windows) that resolves movie/TV
// metadata & artwork from TMDB (when API key is configured) and TVmaze (zero-key TV fallback),
// composes 16:9 cards & posters, caches them under ~/.epsydo/media/, and publishes ready-to-upload
// mipmapped thumbnails without stalling the UI or local thumbnail pools.
class MediaArtService {
public:
    MediaArtService() = default;
    ~MediaArtService();

    MediaArtService(const MediaArtService&) = delete;
    MediaArtService& operator=(const MediaArtService&) = delete;

    void start();
    void requestStop();
    void stop();

    void setTmdbApiKey(std::string key);
    std::string tmdbApiKey() const;
    bool hasTmdbApiKey() const;

    // Replaces queued background lookups for a window/folder. Items already satisfied by local
    // cache or sidecar art are skipped quickly. Cancels any stale queued work for that window.
    void enqueueFolderItems(
            uint64_t windowId,
            uint64_t folderGeneration,
            MediaArtMode mode,
            uint8_t bgR,
            uint8_t bgG,
            uint8_t bgB,
            std::vector<MediaArtJobItem> items);

    void cancelWindow(uint64_t windowId);

    // Drains up to maxCount completed media-art thumbnails matching (windowId, folderGeneration, mode).
    size_t pollCompleted(
            uint64_t windowId,
            uint64_t folderGeneration,
            MediaArtMode mode,
            std::vector<CompletedThumb>& out,
            size_t maxCount);

    bool hasPendingOrCompletedWork() const;

private:
    struct QueuedJob {
        uint64_t windowId = 0;
        uint64_t folderGeneration = 0;
        uint64_t windowToken = 0;
        MediaArtMode mode = MediaArtMode::LandscapeCard;
        uint8_t bgR = 23;
        uint8_t bgG = 23;
        uint8_t bgB = 23;
        size_t fileIndex = 0;
        std::filesystem::path path;
        bool isDirectory = false;
    };

    bool isJobCancelled(uint64_t windowId, uint64_t folderGeneration, uint64_t windowToken) const;
    void workerLoop();
    platform::RgbaBitmap fetchOrLoadOnlineArt(
            const ParsedMediaQuery& query,
            MediaArtMode mode,
            const std::string& tmdbKey,
            int targetW,
            int targetH,
            const std::function<bool()>& isCancelled,
            std::string* outOfficialTitle = nullptr,
            const std::filesystem::path& sourceVideoPath = {});

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool running_ = false;
    bool stopping_ = false;
    std::atomic<bool> stoppingAtomic_{false};

    std::string tmdbApiKey_;
    std::unordered_map<uint64_t, uint64_t> windowTokens_;
    std::unordered_map<uint64_t, uint64_t> windowActiveGen_;
    std::deque<QueuedJob> pending_;
    std::deque<CompletedMediaArt> completed_;
    size_t inFlightCount_ = 0;
    std::vector<std::thread> workers_;

    // Serializes concurrent lookups for the same cacheKey so e.g. 20 episodes of one show
    // trigger a single API request instead of 20 redundant ones.
    std::mutex queryMutex_;
    std::condition_variable queryCv_;
    std::unordered_map<std::string, bool> inFlightQueries_;
};

}  // namespace media_art
