#pragma once

#include "media/media_art/media_art_provider.hpp"

namespace media_art::detail {

// Zero-key movie artwork fallback provider backed by the Wikipedia REST summary API.
class WikipediaMediaArtProvider final : public MediaArtProvider {
public:
    const char* name() const override { return "wiki"; }
    bool supports(const ProviderFetchContext& ctx) const override;
    bool fetchAndCache(
            ProviderFetchContext& ctx,
            CachedIndexEntry& indexEntry,
            platform::RgbaBitmap& outBitmap) const override;
};

}  // namespace media_art::detail
