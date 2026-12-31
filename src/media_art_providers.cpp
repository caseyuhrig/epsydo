#include "media_art_providers.h"

#include "file_utils.h"
#include "media_decode.h"
#include "thumb_generator.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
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

LoadedImage downloadImageUrl(const std::string& url, const std::function<bool()>& isCancelled) {
    if (url.empty()) return {};
    const platform::HttpResponse res = platform::httpGet(url, 10000, {}, isCancelled);
    if (!res.ok() || res.body.empty()) return {};
    return decodeImageMemory(res.body.data(), res.body.size());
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

}  // namespace

// =============================================================================
// TmdbMediaArtProvider
// =============================================================================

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
        const std::filesystem::path epPath = dir / pathFromUtf8(episodeStillFilename(*query.season, *query.episode));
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

// =============================================================================
// TvMazeMediaArtProvider (Zero-key TV fallback)
// =============================================================================

bool TvMazeMediaArtProvider::supports(const ProviderFetchContext& ctx) const {
    return ctx.query.kind == MediaQueryKind::TvShow || ctx.query.kind == MediaQueryKind::TvEpisode;
}

bool TvMazeMediaArtProvider::fetchAndCache(
        ProviderFetchContext& ctx,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap) const {
    const ParsedMediaQuery& query = ctx.query;
    const MediaArtMode mode = ctx.mode;
    const auto& isCancelled = ctx.isCancelled;
    if (!supports(ctx)) return false;

    std::string showId = (indexEntry.isHit && indexEntry.provider == "tvmaze") ? indexEntry.mediaId : std::string{};
    std::string posterUrl;
    std::string bgUrl;

    if (showId.empty()) {
        const std::string searchUrl = "https://api.tvmaze.com/singlesearch/shows?q=" +
                urlEncode(query.title) + "&embed=images";
        const platform::HttpResponse resp = platform::httpGet(searchUrl, 8000, {}, isCancelled);
        if (isCancelled && isCancelled()) return false;
        if (resp.statusCode == 404) {
            indexEntry.found = true;
            indexEntry.isHit = false;
            indexEntry.checkedAt = nowEpochSeconds();
            indexEntry.provider = "tvmaze";
            writeIndexEntry(query.cacheKey, indexEntry);
            return false;
        }
        if (!resp.ok()) return false;
        JsonValue root;
        if (!parseJsonBytes(resp.body, root) || !root.isObject()) return false;
        const int64_t idNum = root.getInt64("id", 0);
        if (idNum <= 0) return false;

        showId = std::to_string(idNum);
        indexEntry.found = true;
        indexEntry.isHit = true;
        indexEntry.checkedAt = nowEpochSeconds();
        indexEntry.provider = "tvmaze";
        indexEntry.mediaType = "tv";
        indexEntry.mediaId = showId;
        indexEntry.title = root.getString("name");
        writeIndexEntry(query.cacheKey, indexEntry);

        if (const JsonValue* imgObj = root.get("image"); imgObj != nullptr && imgObj->isObject()) {
            posterUrl = imgObj->getString("original");
            if (posterUrl.empty()) posterUrl = imgObj->getString("medium");
        }
        if (const JsonValue* emb = root.get("_embedded"); emb != nullptr && emb->isObject()) {
            if (const JsonValue* imgs = emb->get("images"); imgs != nullptr && imgs->isArray()) {
                for (const JsonValue& it : imgs->arrVal) {
                    if (!it.isObject()) continue;
                    const std::string type = toLowerAscii(it.getString("type"));
                    const JsonValue* res = it.get("resolutions");
                    if (res == nullptr || !res->isObject()) continue;
                    const JsonValue* orig = res->get("original");
                    const std::string u = (orig != nullptr && orig->isObject()) ? orig->getString("url") : std::string{};
                    if (u.empty()) continue;
                    if (type == "background" && bgUrl.empty()) bgUrl = u;
                    else if (type == "poster" && posterUrl.empty()) posterUrl = u;
                }
            }
        }
    }

    const std::filesystem::path dir = assetDirFor("tvmaze", "tv", showId);
    const std::filesystem::path posterPath = dir / "poster.png";
    const std::filesystem::path scenePath = dir / "scene_16x9.png";
    const std::filesystem::path cardPath = dir / "card_16x9.png";
    const int cardW = std::clamp(ctx.targetW, 32, ThumbGenerator::MAX_THUMB_DIM);
    const int cardH = std::clamp(ctx.targetH, 32, ThumbGenerator::MAX_THUMB_DIM);

    if (tryLoadCachedAssetForEntry(indexEntry, query, mode, outBitmap, ThumbGenerator::MAX_THUMB_DIM, cardW, cardH)) {
        return true;
    }

    auto fetchTvMazeShowImageUrlsIfNeeded = [&]() {
        if (!posterUrl.empty() || !bgUrl.empty()) return;
        const platform::HttpResponse imgResp = platform::httpGet(
                "https://api.tvmaze.com/shows/" + showId + "/images", 8000, {}, isCancelled);
        if (isCancelled && isCancelled()) return;
        JsonValue imgs;
        if (imgResp.ok() && parseJsonBytes(imgResp.body, imgs) && imgs.isArray()) {
            for (const JsonValue& it : imgs.arrVal) {
                if (!it.isObject()) continue;
                const std::string type = toLowerAscii(it.getString("type"));
                const JsonValue* res = it.get("resolutions");
                if (res == nullptr || !res->isObject()) continue;
                const JsonValue* orig = res->get("original");
                const std::string u = (orig != nullptr && orig->isObject()) ? orig->getString("url") : std::string{};
                if (u.empty()) continue;
                if (type == "background" && bgUrl.empty()) bgUrl = u;
                else if (type == "poster" && posterUrl.empty()) posterUrl = u;
            }
        }
        if (posterUrl.empty()) {
            const platform::HttpResponse showResp = platform::httpGet(
                    "https://api.tvmaze.com/shows/" + showId, 8000, {}, isCancelled);
            JsonValue showRoot;
            if (showResp.ok() && parseJsonBytes(showResp.body, showRoot) && showRoot.isObject()) {
                if (const JsonValue* imgObj = showRoot.get("image"); imgObj != nullptr && imgObj->isObject()) {
                    posterUrl = imgObj->getString("original");
                    if (posterUrl.empty()) posterUrl = imgObj->getString("medium");
                }
            }
        }
    };

    auto ensureTvMazePosterCached = [&]() -> platform::RgbaBitmap {
        platform::RgbaBitmap pBmp;
        if (tryLoadCachedPng(posterPath, pBmp, ThumbGenerator::MAX_THUMB_DIM)) {
            return pBmp;
        }
        fetchTvMazeShowImageUrlsIfNeeded();
        if (isCancelled && isCancelled()) return {};
        if (!posterUrl.empty()) {
            LoadedImage pImg = downloadImageUrl(posterUrl, isCancelled);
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
        const std::filesystem::path epPath = dir / pathFromUtf8(episodeStillFilename(*query.season, *query.episode));
        platform::RgbaBitmap stillBmp;
        if (!tryLoadCachedPng(epPath, stillBmp, ThumbGenerator::MAX_THUMB_DIM)) {
            const std::string epUrl = "https://api.tvmaze.com/shows/" + showId +
                    "/episodebynumber?season=" + std::to_string(*query.season) +
                    "&number=" + std::to_string(*query.episode);
            const platform::HttpResponse epResp = platform::httpGet(epUrl, 8000, {}, isCancelled);
            if (isCancelled && isCancelled()) return false;
            JsonValue epRoot;
            if (epResp.ok() && parseJsonBytes(epResp.body, epRoot) && epRoot.isObject()) {
                if (const JsonValue* imgObj = epRoot.get("image"); imgObj != nullptr && imgObj->isObject()) {
                    std::string stillUrl = imgObj->getString("original");
                    if (stillUrl.empty()) stillUrl = imgObj->getString("medium");
                    if (!stillUrl.empty()) {
                        LoadedImage still = downloadImageUrl(stillUrl, isCancelled);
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
        }
        if (!stillBmp.rgba.empty()) {
            platform::RgbaBitmap posterBmp = ensureTvMazePosterCached();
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

    fetchTvMazeShowImageUrlsIfNeeded();
    if (isCancelled && isCancelled()) return false;

    platform::RgbaBitmap posterBmp = ensureTvMazePosterCached();
    if (isCancelled && isCancelled()) return false;
    if (mode == MediaArtMode::MoviePoster && !posterBmp.rgba.empty()) {
        outBitmap = std::move(posterBmp);
        return true;
    }

    if (mode == MediaArtMode::LandscapeCard) {
        LoadedImage bgImg;
        if (!bgUrl.empty()) {
            bgImg = downloadImageUrl(bgUrl, isCancelled);
            if (isCancelled && isCancelled()) return false;
        }
        if (bgImg.pixels != nullptr && bgImg.width > 0 && bgImg.height > 0 && !posterBmp.rgba.empty()) {
            std::vector<uint8_t> rawScene = coverCropResizeRgba(bgImg.pixels, bgImg.width, bgImg.height, kCardW, kCardH);
            if (!rawScene.empty()) {
                writePngFileAtomic(scenePath, rawScene.data(), kCardW, kCardH);
            }
            std::vector<uint8_t> comp = composeSceneWithCornerPoster(
                    bgImg.pixels, bgImg.width, bgImg.height,
                    posterBmp.rgba.data(), posterBmp.width, posterBmp.height,
                    cardW, cardH);
            if (!comp.empty()) {
                outBitmap.rgba = std::move(comp);
                outBitmap.width = cardW;
                outBitmap.height = cardH;
                outBitmap.isThumbnail = true;
                return true;
            }
        }
        std::vector<uint8_t> card;
        if (!posterBmp.rgba.empty()) {
            card = composeLandscapeCardFromPoster(
                    bgImg.pixels, bgImg.width, bgImg.height,
                    posterBmp.rgba.data(), posterBmp.width, posterBmp.height,
                    kCardW, kCardH);
        } else if (bgImg.pixels != nullptr && bgImg.width > 0 && bgImg.height > 0) {
            card = coverCropResizeRgba(bgImg.pixels, bgImg.width, bgImg.height, kCardW, kCardH);
        }
        if (!card.empty()) {
            writePngFileAtomic(cardPath, card.data(), kCardW, kCardH);
            if (cardW != kCardW || cardH != kCardH) {
                card = coverCropResizeRgba(card.data(), kCardW, kCardH, cardW, cardH);
            }
            outBitmap.rgba = std::move(card);
            outBitmap.width = cardW;
            outBitmap.height = cardH;
            outBitmap.isThumbnail = true;
            return true;
        }
    }
    return false;
}

// =============================================================================
// ItunesMediaArtProvider (Zero-key movie fallback)
// =============================================================================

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

// =============================================================================
// WikipediaMediaArtProvider (Zero-key movie fallback)
// =============================================================================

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

// =============================================================================
// Ordered Provider Fallback Chain
// =============================================================================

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
