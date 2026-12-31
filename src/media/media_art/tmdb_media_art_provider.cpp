#include "media/media_art/tmdb_media_art_provider.hpp"

#include "core/file_utils.hpp"
#include "media/thumb_generator.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace media_art::detail {

namespace {

bool isTmdbBearerToken(const std::string& key) {
    return key.size() > 64 || key.find('.') != std::string::npos;
}

platform::HttpResponse tmdbGetJson(
        const std::string& pathAndQuery,
        const std::string& apiKey,
        const std::function<bool()>& isCancelled) {
    std::string url = "https://api.themoviedb.org/3" + pathAndQuery;
    std::vector<std::pair<std::string, std::string>> headers = {
        {"Accept", "application/json"},
    };
    if (isTmdbBearerToken(apiKey)) {
        headers.emplace_back("Authorization", "Bearer " + apiKey);
    } else {
        url += (url.find('?') == std::string::npos) ? "?api_key=" : "&api_key=";
        url += urlEncode(apiKey);
    }
    return platform::httpGet(url, 8000, headers, isCancelled);
}

std::string pickBestTmdbImagePath(
        const JsonValue* arr,
        const bool requireEnglish,
        const bool requireTextless,
        const bool preferPngLogo = false) {
    if (arr == nullptr || !arr->isArray()) return {};
    double bestScore = -1e9;
    std::string bestPath;
    for (const JsonValue& item : arr->arrVal) {
        if (!item.isObject()) continue;
        const std::string fp = item.getString("file_path");
        if (fp.empty()) continue;
        const JsonValue* langVal = item.get("iso_639_1");
        const bool isNullLang = (langVal == nullptr || langVal->isNull() ||
                                 (langVal->isString() && langVal->strVal.empty()));
        const std::string lang = (!isNullLang && langVal->isString()) ? toLowerAscii(langVal->strVal) : std::string{};
        if (requireEnglish && lang != "en") continue;
        if (requireTextless && !isNullLang) continue;
        if (preferPngLogo) {
            const std::string lowFp = toLowerAscii(fp);
            if (lowFp.size() >= 4 && lowFp.substr(lowFp.size() - 4) == ".svg") continue;
        }
        const double voteAvg = item.getNumber("vote_average", 0.0);
        const double voteCnt = item.getNumber("vote_count", 0.0);
        const double w = item.getNumber("width", 0.0);
        const double h = item.getNumber("height", 1.0);
        const double ar = (h > 0.0) ? (w / h) : 1.0;

        double score = voteAvg * 2.0 + std::min(voteCnt, 20.0) * 0.5 + std::min(w, 1920.0) * 0.001;
        if (!requireEnglish && !requireTextless && lang == "en") score += 4.0;
        if (preferPngLogo && ar >= 1.2 && ar <= 4.5) score += 3.0;
        if (score > bestScore) {
            bestScore = score;
            bestPath = fp;
        }
    }
    return bestPath;
}

}  // namespace

bool TmdbMediaArtProvider::supports(const ProviderFetchContext& ctx) const {
    return !ctx.tmdbApiKey.empty() && ctx.query.valid();
}

bool TmdbMediaArtProvider::fetchAndCache(
        ProviderFetchContext& ctx,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap) const {
    const ParsedMediaQuery& query = ctx.query;
    const MediaArtMode mode = ctx.mode;
    const std::string& apiKey = ctx.tmdbApiKey;
    const auto& isCancelled = ctx.isCancelled;

    const bool isTv = (query.kind == MediaQueryKind::TvShow || query.kind == MediaQueryKind::TvEpisode);
    const std::string mediaType = isTv ? "tv" : "movie";

    std::string mediaId = indexEntry.isHit && indexEntry.provider == "tmdb" ? indexEntry.mediaId : std::string{};
    std::string matchedTitle = indexEntry.title;
    std::string fallbackBackdropPath;
    std::string fallbackPosterPath;

    if (mediaId.empty()) {
        std::string searchUrl = isTv ? "/search/tv?query=" : "/search/movie?query=";
        searchUrl += urlEncode(query.title);
        if (query.year.has_value()) {
            searchUrl += isTv ? "&first_air_date_year=" : "&year=";
            searchUrl += std::to_string(*query.year);
        }
        const platform::HttpResponse resp = tmdbGetJson(searchUrl, apiKey, isCancelled);
        if (isCancelled && isCancelled()) return false;
        if (!resp.ok()) {
            return false;
        }
        JsonValue root;
        if (!parseJsonBytes(resp.body, root) || !root.isObject()) return false;
        const JsonValue* results = root.get("results");
        if ((results == nullptr || !results->isArray() || results->arrVal.empty()) && query.year.has_value()) {
            const std::string fallbackUrl = (isTv ? "/search/tv?query=" : "/search/movie?query=") + urlEncode(query.title);
            const platform::HttpResponse resp2 = tmdbGetJson(fallbackUrl, apiKey, isCancelled);
            if (isCancelled && isCancelled()) return false;
            if (resp2.ok() && parseJsonBytes(resp2.body, root) && root.isObject()) {
                results = root.get("results");
            }
        }
        if (results == nullptr || !results->isArray() || results->arrVal.empty()) {
            indexEntry.found = true;
            indexEntry.isHit = false;
            indexEntry.checkedAt = nowEpochSeconds();
            indexEntry.provider = "tmdb";
            writeIndexEntry(query.cacheKey, indexEntry);
            return false;
        }

        const std::string normQuery = toLowerAscii(query.title);
        const JsonValue* best = &results->arrVal[0];
        double bestScore = -1e9;
        for (size_t i = 0; i < std::min<size_t>(results->arrVal.size(), 6u); i++) {
            const JsonValue& r = results->arrVal[i];
            if (!r.isObject()) continue;
            const std::string t = toLowerAscii(isTv ? r.getString("name") : r.getString("title"));
            const double pop = r.getNumber("popularity", 0.0);
            const double votes = r.getNumber("vote_count", 0.0);
            double sc = std::log1p(std::max(0.0, pop)) * 3.0 + std::log1p(std::max(0.0, votes)) * 1.5 - static_cast<double>(i) * 1.5;
            if (t == normQuery) sc += 25.0;
            else if (t.find(normQuery) != std::string::npos) sc += 8.0;
            if (!r.getString("backdrop_path").empty()) sc += 2.0;
            if (!r.getString("poster_path").empty()) sc += 2.0;
            if (sc > bestScore) {
                bestScore = sc;
                best = &r;
            }
        }
        const int64_t idNum = best->getInt64("id", 0);
        if (idNum <= 0) return false;
        mediaId = std::to_string(idNum);
        matchedTitle = isTv ? best->getString("name") : best->getString("title");
        fallbackBackdropPath = best->getString("backdrop_path");
        fallbackPosterPath = best->getString("poster_path");

        indexEntry.found = true;
        indexEntry.isHit = true;
        indexEntry.checkedAt = nowEpochSeconds();
        indexEntry.provider = "tmdb";
        indexEntry.mediaType = mediaType;
        indexEntry.mediaId = mediaId;
        indexEntry.title = matchedTitle;
        writeIndexEntry(query.cacheKey, indexEntry);
    }

    const std::filesystem::path dir = assetDirFor("tmdb", mediaType, mediaId);
    const std::filesystem::path cardPath = dir / "card_16x9.png";
    const std::filesystem::path scenePath = dir / "scene_16x9.png";
    const std::filesystem::path posterPath = dir / "poster.png";
    const int cardW = std::clamp(ctx.targetW, 32, ThumbGenerator::MAX_THUMB_DIM);
    const int cardH = std::clamp(ctx.targetH, 32, ThumbGenerator::MAX_THUMB_DIM);

    if (tryLoadCachedAssetForEntry(indexEntry, query, mode, outBitmap, ThumbGenerator::MAX_THUMB_DIM, cardW, cardH)) {
        return true;
    }

    auto ensureTmdbPosterCached = [&](const std::string& candidatePosterPath) -> platform::RgbaBitmap {
        platform::RgbaBitmap pBmp;
        if (tryLoadCachedPng(posterPath, pBmp, ThumbGenerator::MAX_THUMB_DIM)) {
            return pBmp;
        }
        std::string pPath = candidatePosterPath;
        if (pPath.empty()) {
            const platform::HttpResponse detResp = tmdbGetJson("/" + mediaType + "/" + mediaId, apiKey, isCancelled);
            JsonValue detRoot;
            if (detResp.ok() && parseJsonBytes(detResp.body, detRoot) && detRoot.isObject()) {
                pPath = detRoot.getString("poster_path");
            }
        }
        if (!pPath.empty()) {
            LoadedImage pImg = downloadImageUrl("https://image.tmdb.org/t/p/w500" + pPath, isCancelled);
            if (!(isCancelled && isCancelled()) && pImg.pixels != nullptr && pImg.width > 0 && pImg.height > 0) {
                pBmp = fitImageToMaxDim(pImg, ThumbGenerator::MAX_THUMB_DIM);
                if (!pBmp.rgba.empty()) {
                    writePngFileAtomic(posterPath, pBmp.rgba.data(), pBmp.width, pBmp.height);
                    return pBmp;
                }
            }
        }
        return {};
    };

    if (mode == MediaArtMode::LandscapeCard &&
        query.kind == MediaQueryKind::TvEpisode &&
        query.season.has_value() && query.episode.has_value()) {
        const std::filesystem::path epPath = dir / file_utils::pathFromUtf8(episodeStillFilename(*query.season, *query.episode));
        platform::RgbaBitmap stillBmp;
        if (!tryLoadCachedPng(epPath, stillBmp, ThumbGenerator::MAX_THUMB_DIM)) {
            const std::string epUrl = "/tv/" + mediaId + "/season/" + std::to_string(*query.season) +
                    "/episode/" + std::to_string(*query.episode);
            const platform::HttpResponse epResp = tmdbGetJson(epUrl, apiKey, isCancelled);
            if (isCancelled && isCancelled()) return false;
            JsonValue epRoot;
            if (epResp.ok() && parseJsonBytes(epResp.body, epRoot) && epRoot.isObject()) {
                const std::string stillPath = epRoot.getString("still_path");
                if (!stillPath.empty()) {
                    LoadedImage still = downloadImageUrl("https://image.tmdb.org/t/p/w500" + stillPath, isCancelled);
                    if (isCancelled && isCancelled()) return false;
                    if (still.pixels != nullptr && still.width > 0 && still.height > 0) {
                        std::vector<uint8_t> rawStill = coverCropResizeRgba(
                                still.pixels, still.width, still.height, kCardW, kCardH);
                        if (!rawStill.empty()) {
                            writePngFileAtomic(epPath, rawStill.data(), kCardW, kCardH);
                            stillBmp.rgba = std::move(rawStill);
                            stillBmp.width = kCardW;
                            stillBmp.height = kCardH;
                            stillBmp.isThumbnail = true;
                        }
                    }
                }
            }
        }
        if (!stillBmp.rgba.empty()) {
            platform::RgbaBitmap posterBmp = ensureTmdbPosterCached(fallbackPosterPath);
            if (isCancelled && isCancelled()) return false;
            if (!posterBmp.rgba.empty()) {
                std::vector<uint8_t> comp = composeSceneWithCornerPoster(
                        stillBmp.rgba.data(), stillBmp.width, stillBmp.height,
                        posterBmp.rgba.data(), posterBmp.width, posterBmp.height,
                        cardW, cardH);
                if (!comp.empty()) {
                    outBitmap.rgba = std::move(comp);
                    outBitmap.width = cardW;
                    outBitmap.height = cardH;
                    outBitmap.isThumbnail = true;
                    return true;
                }
            } else {
                file_utils::writeFileAtomic(dir / "no_poster.flag", "1\n");
            }
            std::vector<uint8_t> fitted = coverCropResizeRgba(
                    stillBmp.rgba.data(), stillBmp.width, stillBmp.height, cardW, cardH);
            if (!fitted.empty()) {
                outBitmap.rgba = std::move(fitted);
                outBitmap.width = cardW;
                outBitmap.height = cardH;
                outBitmap.isThumbnail = true;
                return true;
            }
        }
    }

    const std::string imagesUrl = "/" + mediaType + "/" + mediaId + "/images?include_image_language=en,null";
    const platform::HttpResponse imgResp = tmdbGetJson(imagesUrl, apiKey, isCancelled);
    if (isCancelled && isCancelled()) return false;
    JsonValue imgRoot;
    const bool hasImagesJson = imgResp.ok() && parseJsonBytes(imgResp.body, imgRoot) && imgRoot.isObject();

    std::string enBackdrop = hasImagesJson ? pickBestTmdbImagePath(imgRoot.get("backdrops"), true, false) : std::string{};
    std::string cleanBackdrop = hasImagesJson ? pickBestTmdbImagePath(imgRoot.get("backdrops"), false, true) : std::string{};
    std::string anyBackdrop = hasImagesJson ? pickBestTmdbImagePath(imgRoot.get("backdrops"), false, false) : std::string{};
    std::string enLogo = hasImagesJson ? pickBestTmdbImagePath(imgRoot.get("logos"), true, false, true) : std::string{};
    if (enLogo.empty() && hasImagesJson) {
        enLogo = pickBestTmdbImagePath(imgRoot.get("logos"), false, false, true);
    }
    std::string bestPoster = hasImagesJson ? pickBestTmdbImagePath(imgRoot.get("posters"), true, false) : std::string{};
    if (bestPoster.empty() && hasImagesJson) {
        bestPoster = pickBestTmdbImagePath(imgRoot.get("posters"), false, false);
    }
    if (bestPoster.empty()) bestPoster = fallbackPosterPath;
    if (cleanBackdrop.empty()) cleanBackdrop = !anyBackdrop.empty() ? anyBackdrop : fallbackBackdropPath;

    if (mode == MediaArtMode::MoviePoster) {
        if (!bestPoster.empty()) {
            LoadedImage posterImg = downloadImageUrl("https://image.tmdb.org/t/p/w500" + bestPoster, isCancelled);
            if (isCancelled && isCancelled()) return false;
            platform::RgbaBitmap fitted = fitImageToMaxDim(posterImg, ThumbGenerator::MAX_THUMB_DIM);
            if (!fitted.rgba.empty()) {
                writePngFileAtomic(posterPath, fitted.rgba.data(), fitted.width, fitted.height);
                outBitmap = std::move(fitted);
                return true;
            }
        }
        const std::string fb = !enBackdrop.empty() ? enBackdrop : cleanBackdrop;
        if (!fb.empty()) {
            LoadedImage bdImg = downloadImageUrl("https://image.tmdb.org/t/p/w780" + fb, isCancelled);
            if (isCancelled && isCancelled()) return false;
            platform::RgbaBitmap fitted = fitImageToMaxDim(bdImg, ThumbGenerator::MAX_THUMB_DIM);
            if (!fitted.rgba.empty()) {
                writePngFileAtomic(posterPath, fitted.rgba.data(), fitted.width, fitted.height);
                outBitmap = std::move(fitted);
                return true;
            }
        }
        return false;
    }

    std::vector<uint8_t> cardRgba;

    if (!enBackdrop.empty()) {
        LoadedImage bd = downloadImageUrl("https://image.tmdb.org/t/p/w780" + enBackdrop, isCancelled);
        if (isCancelled && isCancelled()) return false;
        if (bd.pixels != nullptr && bd.width > 0 && bd.height > 0) {
            cardRgba = coverCropResizeRgba(bd.pixels, bd.width, bd.height, kCardW, kCardH);
        }
    }

    if (cardRgba.empty() && !cleanBackdrop.empty() && !enLogo.empty()) {
        LoadedImage bd = downloadImageUrl("https://image.tmdb.org/t/p/w780" + cleanBackdrop, isCancelled);
        if (isCancelled && isCancelled()) return false;
        LoadedImage logo = downloadImageUrl("https://image.tmdb.org/t/p/w500" + enLogo, isCancelled);
        if (isCancelled && isCancelled()) return false;
        if (bd.pixels != nullptr && logo.pixels != nullptr &&
            bd.width > 0 && bd.height > 0 && logo.width > 0 && logo.height > 0) {
            cardRgba = composeLandscapeCardWithLogo(
                    bd.pixels, bd.width, bd.height,
                    logo.pixels, logo.width, logo.height,
                    kCardW, kCardH);
        }
    }

    if (cardRgba.empty() && !bestPoster.empty()) {
        LoadedImage posterImg = downloadImageUrl("https://image.tmdb.org/t/p/w500" + bestPoster, isCancelled);
        if (isCancelled && isCancelled()) return false;
        LoadedImage bdImg;
        if (!cleanBackdrop.empty()) {
            bdImg = downloadImageUrl("https://image.tmdb.org/t/p/w780" + cleanBackdrop, isCancelled);
            if (isCancelled && isCancelled()) return false;
        }
        if (posterImg.pixels != nullptr && posterImg.width > 0 && posterImg.height > 0) {
            platform::RgbaBitmap fittedPoster = fitImageToMaxDim(posterImg, ThumbGenerator::MAX_THUMB_DIM);
            if (!fittedPoster.rgba.empty()) {
                writePngFileAtomic(posterPath, fittedPoster.rgba.data(), fittedPoster.width, fittedPoster.height);
            }
            if (bdImg.pixels != nullptr && bdImg.width > 0 && bdImg.height > 0) {
                std::vector<uint8_t> rawScene = coverCropResizeRgba(bdImg.pixels, bdImg.width, bdImg.height, kCardW, kCardH);
                if (!rawScene.empty()) {
                    writePngFileAtomic(scenePath, rawScene.data(), kCardW, kCardH);
                }
                std::vector<uint8_t> comp = composeSceneWithCornerPoster(
                        bdImg.pixels, bdImg.width, bdImg.height,
                        posterImg.pixels, posterImg.width, posterImg.height,
                        cardW, cardH);
                if (!comp.empty()) {
                    outBitmap.rgba = std::move(comp);
                    outBitmap.width = cardW;
                    outBitmap.height = cardH;
                    outBitmap.isThumbnail = true;
                    return true;
                }
            }
            if (bdImg.pixels == nullptr) {
                file_utils::writeFileAtomic(dir / "poster_only.flag", "1\n");
            }
            cardRgba = composeLandscapeCardFromPoster(
                    bdImg.pixels, bdImg.width, bdImg.height,
                    posterImg.pixels, posterImg.width, posterImg.height,
                    kCardW, kCardH);
        }
    }

    if (cardRgba.empty() && !cleanBackdrop.empty()) {
        LoadedImage bd = downloadImageUrl("https://image.tmdb.org/t/p/w780" + cleanBackdrop, isCancelled);
        if (isCancelled && isCancelled()) return false;
        if (bd.pixels != nullptr && bd.width > 0 && bd.height > 0) {
            cardRgba = coverCropResizeRgba(bd.pixels, bd.width, bd.height, kCardW, kCardH);
        }
    }

    if (cardRgba.empty()) return false;

    writePngFileAtomic(cardPath, cardRgba.data(), kCardW, kCardH);
    outBitmap.rgba = std::move(cardRgba);
    outBitmap.width = kCardW;
    outBitmap.height = kCardH;
    outBitmap.isThumbnail = true;
    return true;
}

}  // namespace media_art::detail
