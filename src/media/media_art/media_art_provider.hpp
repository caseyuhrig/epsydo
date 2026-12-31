#pragma once

#include "media/media_art_internal.hpp"

#include <filesystem>
#include <functional>
#include <string>

namespace media_art::detail {

struct ProviderFetchContext {
    const ParsedMediaQuery& query;
    MediaArtMode mode = MediaArtMode::LandscapeCard;
    std::string tmdbApiKey;
    int targetW = kCardW;
    int targetH = kCardH;
    std::filesystem::path sourceVideoPath;
    std::function<bool()> isCancelled;
    bool gotFreeServerResponse = false;
};

// Abstract base class for online media artwork providers (TMDB, TVmaze, iTunes, Wikipedia).
class MediaArtProvider {
public:
    virtual ~MediaArtProvider() = default;
    virtual const char* name() const = 0;
    virtual bool supports(const ProviderFetchContext& ctx) const = 0;
    virtual bool fetchAndCache(
            ProviderFetchContext& ctx,
            CachedIndexEntry& indexEntry,
            platform::RgbaBitmap& outBitmap) const = 0;
};

// Shared helpers used by concrete MediaArtProvider subclasses.
LoadedImage downloadImageUrl(const std::string& url, const std::function<bool()>& isCancelled);
std::string normalizeAlnumLower(const std::string& s);
bool savePosterAndCardFromImage(
        const LoadedImage& posterImg,
        const std::filesystem::path& dir,
        MediaArtMode mode,
        platform::RgbaBitmap& outBitmap,
        const std::filesystem::path& sourceVideoPath,
        int targetW,
        int targetH,
        const std::function<bool()>& isCancelled);

// Runs the ordered provider fallback chain (TMDB -> TVmaze -> iTunes -> Wikipedia).
bool fetchOnlineArtViaProviders(
        ProviderFetchContext& ctx,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap);

}  // namespace media_art::detail
