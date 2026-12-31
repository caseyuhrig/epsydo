#include "media/media_art/tvmaze_media_art_provider.hpp"

#include "core/file_utils.hpp"
#include "media/thumb_generator.hpp"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace media_art::detail {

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
        const std::filesystem::path epPath = dir / file_utils::pathFromUtf8(episodeStillFilename(*query.season, *query.episode));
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

}  // namespace media_art::detail
