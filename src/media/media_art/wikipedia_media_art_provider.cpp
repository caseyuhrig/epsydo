#include "media/media_art/wikipedia_media_art_provider.hpp"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

namespace media_art::detail {

bool WikipediaMediaArtProvider::supports(const ProviderFetchContext& ctx) const {
    return ctx.query.kind == MediaQueryKind::Movie;
}

bool WikipediaMediaArtProvider::fetchAndCache(
        ProviderFetchContext& ctx,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap) const {
    const ParsedMediaQuery& query = ctx.query;
    const auto& isCancelled = ctx.isCancelled;
    if (!supports(ctx)) return false;

    std::vector<std::string> candidateTitles;
    if (query.year.has_value()) {
        candidateTitles.push_back(query.title + " (" + std::to_string(*query.year) + " film)");
        candidateTitles.push_back(query.title + " (film)");
        candidateTitles.push_back(query.title);
    } else {
        candidateTitles.push_back(query.title + " (film)");
        candidateTitles.push_back(query.title);
    }

    auto looksLikeFilmArticle = [&](const JsonValue& root, const bool requireFilmWord) -> bool {
        const std::string desc = toLowerAscii(root.getString("description"));
        const std::string extract = toLowerAscii(root.getString("extract"));
        const std::string combined = desc + " " + extract;
        const bool mentionsFilm =
                combined.find("film") != std::string::npos ||
                combined.find("documentary") != std::string::npos ||
                combined.find("movie") != std::string::npos;
        if (requireFilmWord && !mentionsFilm) return false;
        if (query.year.has_value()) {
            const std::string y0 = std::to_string(*query.year);
            const std::string yPrev = std::to_string(*query.year - 1);
            const std::string yNext = std::to_string(*query.year + 1);
            if (combined.find(y0) == std::string::npos &&
                combined.find(yPrev) == std::string::npos &&
                combined.find(yNext) == std::string::npos) {
                return false;
            }
        }
        return true;
    };

    for (size_t i = 0; i < candidateTitles.size(); i++) {
        if (isCancelled && isCancelled()) return false;
        std::string pageSlug = candidateTitles[i];
        std::replace(pageSlug.begin(), pageSlug.end(), ' ', '_');
        const std::string url = "https://en.wikipedia.org/api/rest_v1/page/summary/" + urlEncode(pageSlug);
        const platform::HttpResponse resp = platform::httpGet(
                url, 8000, {{"Accept", "application/json"}}, isCancelled);
        if (isCancelled && isCancelled()) return false;
        if (resp.ok() || resp.statusCode == 404) {
            ctx.gotFreeServerResponse = true;
        }
        if (!resp.ok()) continue;

        JsonValue root;
        if (!parseJsonBytes(resp.body, root) || !root.isObject()) continue;
        if (root.getString("type") != "standard") continue;

        const bool explicitYearFilmTitle = (i == 0 && query.year.has_value());
        if (!looksLikeFilmArticle(root, !explicitYearFilmTitle)) continue;

        std::string imgUrl;
        if (const JsonValue* thumb = root.get("thumbnail"); thumb != nullptr && thumb->isObject()) {
            imgUrl = thumb->getString("source");
        }
        if (const JsonValue* orig = root.get("originalimage"); orig != nullptr && orig->isObject()) {
            const std::string origSrc = orig->getString("source");
            const double origW = orig->getNumber("width", 0.0);
            const std::string lowOrig = toLowerAscii(origSrc);
            const bool isSvg = (lowOrig.size() >= 4 && lowOrig.substr(lowOrig.size() - 4) == ".svg");
            if (!origSrc.empty() && !isSvg && origW <= 2200.0) {
                imgUrl = origSrc;
            }
        }
        if (imgUrl.empty()) continue;

        LoadedImage posterImg = downloadImageUrl(imgUrl, isCancelled);
        if (isCancelled && isCancelled()) return false;
        if (posterImg.pixels == nullptr || posterImg.width < 100 || posterImg.height < 100) continue;

        const std::string idStr = hexHash64(query.cacheKey);
        const std::filesystem::path dir = assetDirFor("wiki", "movie", idStr);
        if (!savePosterAndCardFromImage(
                    posterImg, dir, ctx.mode, outBitmap, ctx.sourceVideoPath, ctx.targetW, ctx.targetH, isCancelled)) {
            continue;
        }

        indexEntry.found = true;
        indexEntry.isHit = true;
        indexEntry.checkedAt = nowEpochSeconds();
        indexEntry.provider = "wiki";
        indexEntry.mediaType = "movie";
        indexEntry.mediaId = idStr;
        indexEntry.title = root.getString("title", query.title);
        writeIndexEntry(query.cacheKey, indexEntry);
        return true;
    }
    return false;
}

}  // namespace media_art::detail
