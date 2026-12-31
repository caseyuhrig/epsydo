#pragma once

#include "media_art_internal.h"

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

class TmdbMediaArtProvider final : public MediaArtProvider {
public:
    const char* name() const override { return "tmdb"; }
    bool supports(const ProviderFetchContext& ctx) const override;
    bool fetchAndCache(
            ProviderFetchContext& ctx,
            CachedIndexEntry& indexEntry,
            platform::RgbaBitmap& outBitmap) const override;
};

class TvMazeMediaArtProvider final : public MediaArtProvider {
public:
    const char* name() const override { return "tvmaze"; }
    bool supports(const ProviderFetchContext& ctx) const override;
    bool fetchAndCache(
            ProviderFetchContext& ctx,
            CachedIndexEntry& indexEntry,
            platform::RgbaBitmap& outBitmap) const override;
};

class ItunesMediaArtProvider final : public MediaArtProvider {
public:
    const char* name() const override { return "itunes"; }
    bool supports(const ProviderFetchContext& ctx) const override;
    bool fetchAndCache(
            ProviderFetchContext& ctx,
            CachedIndexEntry& indexEntry,
            platform::RgbaBitmap& outBitmap) const override;
};

class WikipediaMediaArtProvider final : public MediaArtProvider {
public:
    const char* name() const override { return "wiki"; }
    bool supports(const ProviderFetchContext& ctx) const override;
    bool fetchAndCache(
            ProviderFetchContext& ctx,
            CachedIndexEntry& indexEntry,
            platform::RgbaBitmap& outBitmap) const override;
};

// Runs the ordered provider fallback chain (TMDB -> TVmaze -> iTunes -> Wikipedia).
bool fetchOnlineArtViaProviders(
        ProviderFetchContext& ctx,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap);

}  // namespace media_art::detail
