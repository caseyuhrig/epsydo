#pragma once

#include "media/media_art/media_art_provider.hpp"

namespace media_art::detail {

class TmdbMediaArtProvider final : public MediaArtProvider {
public:
    const char* name() const override { return "tmdb"; }
    bool supports(const ProviderFetchContext& ctx) const override;
    bool fetchAndCache(
            ProviderFetchContext& ctx,
            CachedIndexEntry& indexEntry,
            platform::RgbaBitmap& outBitmap) const override;
};

}  // namespace media_art::detail
