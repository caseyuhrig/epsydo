#include "media/media_art/media_art_provider.hpp"

#include "core/file_utils.hpp"
#include "media/media_art/itunes_media_art_provider.hpp"
#include "media/media_art/tmdb_media_art_provider.hpp"
#include "media/media_art/tvmaze_media_art_provider.hpp"
#include "media/media_art/wikipedia_media_art_provider.hpp"
#include "media/media_decode.hpp"
#include "media/thumb_generator.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <utility>
#include <vector>

namespace media_art::detail {

LoadedImage downloadImageUrl(const std::string& url, const std::function<bool()>& isCancelled) {
    if (url.empty()) return {};
    const platform::HttpResponse res = platform::httpGet(url, 10000, {}, isCancelled);
    if (!res.ok() || res.body.empty()) return {};
    return decodeImageMemory(res.body.data(), res.body.size());
}

std::string normalizeAlnumLower(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    return out;
}

bool savePosterAndCardFromImage(
        const LoadedImage& posterImg,
        const std::filesystem::path& dir,
        const MediaArtMode mode,
        platform::RgbaBitmap& outBitmap,
        const std::filesystem::path& sourceVideoPath,
        const int targetW,
        const int targetH,
        const std::function<bool()>& isCancelled) {
    if (posterImg.pixels == nullptr || posterImg.width < 80 || posterImg.height < 80) return false;
    platform::RgbaBitmap fittedPoster = fitImageToMaxDim(posterImg, ThumbGenerator::MAX_THUMB_DIM);
    if (fittedPoster.rgba.empty()) return false;
    writePngFileAtomic(dir / "poster.png", fittedPoster.rgba.data(), fittedPoster.width, fittedPoster.height);
    file_utils::writeFileAtomic(dir / "poster_only.flag", "1\n");

    std::vector<uint8_t> card = composeLandscapeCardFromPoster(
            nullptr, 0, 0, posterImg.pixels, posterImg.width, posterImg.height, kCardW, kCardH);
    if (!card.empty()) {
        writePngFileAtomic(dir / "card_16x9.png", card.data(), kCardW, kCardH);
    }

    if (mode == MediaArtMode::MoviePoster) {
        outBitmap = std::move(fittedPoster);
        return true;
    }

    if (!sourceVideoPath.empty()) {
        const int cardW = std::clamp(targetW, 32, ThumbGenerator::MAX_THUMB_DIM);
        const int cardH = std::clamp(targetH, 32, ThumbGenerator::MAX_THUMB_DIM);
        platform::RgbaBitmap sceneBmp = media::extractBestVideoSceneRgba(
                sourceVideoPath, ThumbGenerator::MAX_THUMB_DIM, /*timeoutMs=*/5500, isCancelled);
        if (!(isCancelled && isCancelled()) && !sceneBmp.rgba.empty() && sceneBmp.width > 0 && sceneBmp.height > 0) {
            writePngFileAtomic(dir / "video_scene.png", sceneBmp.rgba.data(), sceneBmp.width, sceneBmp.height);
            std::vector<uint8_t> comp = composeSceneWithCornerPoster(
                    sceneBmp.rgba.data(), sceneBmp.width, sceneBmp.height,
                    fittedPoster.rgba.data(), fittedPoster.width, fittedPoster.height,
                    cardW, cardH);
            if (!comp.empty()) {
                outBitmap.rgba = std::move(comp);
                outBitmap.width = cardW;
                outBitmap.height = cardH;
                outBitmap.isThumbnail = true;
                return true;
            }
        }
    }

    if (!card.empty()) {
        outBitmap.rgba = std::move(card);
        outBitmap.width = kCardW;
        outBitmap.height = kCardH;
        outBitmap.isThumbnail = true;
        return true;
    }
    return false;
}

bool fetchOnlineArtViaProviders(
        ProviderFetchContext& ctx,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap) {
    static const TmdbMediaArtProvider kTmdb;
    static const TvMazeMediaArtProvider kTvMaze;
    static const ItunesMediaArtProvider kItunes;
    static const WikipediaMediaArtProvider kWikipedia;
    static const std::array<const MediaArtProvider*, 4> kProviders = {
        &kTmdb, &kTvMaze, &kItunes, &kWikipedia,
    };

    for (const MediaArtProvider* provider : kProviders) {
        if (ctx.isCancelled && ctx.isCancelled()) return false;
        if (!provider->supports(ctx)) continue;
        if (provider->fetchAndCache(ctx, indexEntry, outBitmap)) {
            return true;
        }
    }

    if (ctx.isCancelled && ctx.isCancelled()) return false;
    if (ctx.query.kind == MediaQueryKind::Movie && ctx.gotFreeServerResponse && !indexEntry.found) {
        indexEntry.found = true;
        indexEntry.isHit = false;
        indexEntry.checkedAt = nowEpochSeconds();
        indexEntry.provider = "free";
        writeIndexEntry(ctx.query.cacheKey, indexEntry);
    }
    return false;
}

}  // namespace media_art::detail
