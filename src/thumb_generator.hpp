#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct ThumbMipLevel {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> rgba;
};

struct CompletedThumb {
    uint64_t folderGeneration = 0;
    size_t fileIndex = 0;
    int width = 0;
    int height = 0;
    std::vector<ThumbMipLevel> mips;
    bool bottomIsLight = false;
    bool isFullFrameThumb = false;
    bool fromMediaArt = false;
    bool isMoviePoster = false;
    bool freshlyGenerated = false;
    uint16_t colorMask = 0;
    std::string mediaTitle;
    bool failed = false;
};

// Custom thumbnail generator with polymorphic per-type provider dispatch, hung-Shell
// recovery, native page-1 PDF rendering (for large PDFs and Shell fallbacks), and disk
// caching under ~/.epsydo/thumbs/<path>/<filename>.thumb512.png (plus .sine2sa4.png for
// audio and .folder512v6.png for folders).
class ThumbGenerator {
public:
    static constexpr int MAX_THUMB_DIM = 512;
    static constexpr uint8_t THUMB_MIP_LEVELS = 5;  // 512, 256, 128, 64, 32 (levels 1..4 fit 256px 2x2 quadrants)

    // PDFs larger than 20 MB bypass Windows Shell and render page 1 natively to avoid
    // slow/hanging third-party Shell PDF handlers.
    static constexpr uint64_t LARGE_PDF_THRESHOLD_BYTES = 20ull * 1024ull * 1024ull;
    static constexpr uint64_t LARGE_IMAGE_THRESHOLD_BYTES = 25ull * 1024ull * 1024ull;
    static constexpr uint64_t LARGE_SHELL_FILE_THRESHOLD_BYTES = 50ull * 1024ull * 1024ull;

    static constexpr int SHELL_TIMEOUT_MS = 2500;
    static constexpr int SHELL_CACHE_ONLY_TIMEOUT_MS = 1000;
    static constexpr int PDF_RENDER_TIMEOUT_MS = 15000;

    static bool isPdfExtension(const std::filesystem::path& path);

    // Computes the canonical ~/.epsydo/thumbs/<path>/<filename><suffix> cache path for a
    // resolved source file or directory (.thumb512.png, .sine2sa4.png, or .folder512v6.png).
    static std::filesystem::path cachePathFor(const std::filesystem::path& sourcePath);

    // Removes the cached folder collage PNG for dirPath so the parent view regenerates it
    // using newly generated child thumbnails/media art.
    static void invalidateFolderThumbCache(const std::filesystem::path& dirPath);

    static bool isThumbCacheFresh(
            const std::filesystem::path& thumbPath, const std::filesystem::path& sourcePath);

    // Builds an edge-padded sRGB-correct mipmap chain (THUMB_MIP_LEVELS levels) safe for
    // sub-rect SAMPLER_2D_ARRAY uploads with LINEAR_MIPMAP_LINEAR filtering.
    static std::vector<ThumbMipLevel> buildMipChain(
            const uint8_t* rgba, int width, int height, bool opaqueEdgeClamp);

    // Classifies whether generating a thumbnail for sourcePath is potentially slow/heavy
    // (e.g. uncached >20 MB PDF, uncached video, huge image/file) so ThumbCache can route it
    // to a dedicated heavy-file worker lane without starving fast thumbnails.
    static bool isHeavyJob(const std::filesystem::path& sourcePath);

    CompletedThumb generate(
            uint64_t folderGeneration,
            size_t fileIndex,
            const std::filesystem::path& sourcePath,
            uint8_t bgR,
            uint8_t bgG,
            uint8_t bgB,
            const std::function<bool()>& isCancelled,
            bool useMoviePosters = false,
            bool allowOnlineMediaArt = true) const;
};
