#include "media/media_art/itunes_media_art_provider.hpp"

#include <cstdlib>
#include <filesystem>
#include <string>

namespace media_art::detail {

bool ItunesMediaArtProvider::supports(const ProviderFetchContext& ctx) const {
    return ctx.query.kind == MediaQueryKind::Movie;
}

bool ItunesMediaArtProvider::fetchAndCache(
        ProviderFetchContext& ctx,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap) const {
    const ParsedMediaQuery& query = ctx.query;
    const auto& isCancelled = ctx.isCancelled;
    if (!supports(ctx)) return false;

    const std::string searchUrl =
            "https://itunes.apple.com/search?media=movie&entity=movie&limit=8&term=" + urlEncode(query.title);
    const platform::HttpResponse resp = platform::httpGet(searchUrl, 8000, {}, isCancelled);
    if (isCancelled && isCancelled()) return false;
    if (!resp.ok()) return false;
    ctx.gotFreeServerResponse = true;

    JsonValue root;
    if (!parseJsonBytes(resp.body, root) || !root.isObject()) return false;
    const JsonValue* results = root.get("results");
    if (results == nullptr || !results->isArray() || results->arrVal.empty()) return false;

    const std::string normQuery = normalizeAlnumLower(query.title);
    const JsonValue* best = nullptr;
    int bestScore = -1;

    for (const JsonValue& item : results->arrVal) {
        if (!item.isObject()) continue;
        std::string trackName = item.getString("trackName");
        if (trackName.empty()) continue;
        if (trackName.size() > 7 && trackName.back() == ')') {
            const size_t open = trackName.rfind(" (");
            if (open != std::string::npos && trackName.size() - open == 7) {
                const std::string yrStr = trackName.substr(open + 2, 4);
                if (isDigitsOnly(yrStr) && isValidReleaseYear(std::atoi(yrStr.c_str()))) {
                    trackName = trackName.substr(0, open);
                }
            }
        }
        const std::string normTrack = normalizeAlnumLower(trackName);
        if (normTrack.empty()) continue;

        int itemYear = 0;
        const std::string relDate = item.getString("releaseDate");
        if (relDate.size() >= 4 && isDigitsOnly(relDate.substr(0, 4))) {
            itemYear = std::atoi(relDate.substr(0, 4).c_str());
        }
        if (query.year.has_value() && itemYear > 0 && std::abs(itemYear - *query.year) > 1) {
            continue;
        }

        const bool exactMatch = (normTrack == normQuery);
        const bool prefixMatch = !exactMatch && query.year.has_value() &&
                (normTrack.rfind(normQuery, 0) == 0 || normQuery.rfind(normTrack, 0) == 0);
        if (!exactMatch && !prefixMatch) continue;

        int score = exactMatch ? 100 : 50;
        if (query.year.has_value() && itemYear == *query.year) score += 25;
        if (!item.getString("artworkUrl100").empty()) score += 10;
        if (score > bestScore) {
            bestScore = score;
            best = &item;
        }
    }

    if (best == nullptr) return false;
    const int64_t trackId = best->getInt64("trackId", 0);
    std::string artUrl = best->getString("artworkUrl100");
    if (trackId <= 0 || artUrl.empty()) return false;

    std::string hiResUrl = artUrl;
    if (const size_t pos = hiResUrl.rfind("100x100bb"); pos != std::string::npos) {
        hiResUrl.replace(pos, 9, "600x900bb");
    }

    LoadedImage posterImg = downloadImageUrl(hiResUrl, isCancelled);
    if (isCancelled && isCancelled()) return false;
    if (posterImg.pixels == nullptr && hiResUrl != artUrl) {
        posterImg = downloadImageUrl(artUrl, isCancelled);
        if (isCancelled && isCancelled()) return false;
    }
    if (posterImg.pixels == nullptr || posterImg.width < 80 || posterImg.height < 80) return false;

    const std::string idStr = std::to_string(trackId);
    const std::filesystem::path dir = assetDirFor("itunes", "movie", idStr);
    if (!savePosterAndCardFromImage(
                posterImg, dir, ctx.mode, outBitmap, ctx.sourceVideoPath, ctx.targetW, ctx.targetH, isCancelled)) {
        return false;
    }

    indexEntry.found = true;
    indexEntry.isHit = true;
    indexEntry.checkedAt = nowEpochSeconds();
    indexEntry.provider = "itunes";
    indexEntry.mediaType = "movie";
    indexEntry.mediaId = idStr;
    indexEntry.title = best->getString("trackName");
    writeIndexEntry(query.cacheKey, indexEntry);
    return true;
}

}  // namespace media_art::detail
