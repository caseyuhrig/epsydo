#pragma once

#include "media/image_io.hpp"
#include "media/media_art.hpp"
#include "platform/platform.hpp"

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace media_art::detail {

constexpr int kCardW = 512;
constexpr int kCardH = 288;
constexpr int64_t kNegativeCacheTtlSec = 7ll * 24ll * 3600ll;

struct CachedIndexEntry {
    bool found = false;
    bool isHit = false;
    int64_t checkedAt = 0;
    std::string provider;     // "tmdb", "tvmaze", "itunes", "wiki", "free"
    std::string mediaType;    // "movie" or "tv"
    std::string mediaId;      // numeric or hashed ID as string
    std::string title;
};

// Lightweight self-contained JSON value & parser (handles TMDB, TVmaze, iTunes, Wikipedia responses).
struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
    bool boolVal = false;
    double numVal = 0.0;
    std::string strVal;
    std::vector<JsonValue> arrVal;
    std::map<std::string, JsonValue> objVal;

    bool isNull() const { return type == Type::Null; }
    bool isString() const { return type == Type::String; }
    bool isNumber() const { return type == Type::Number; }
    bool isArray() const { return type == Type::Array; }
    bool isObject() const { return type == Type::Object; }

    const JsonValue* get(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        const auto it = objVal.find(key);
        return (it != objVal.end()) ? &it->second : nullptr;
    }

    std::string getString(const std::string& key, const std::string& def = {}) const {
        const JsonValue* v = get(key);
        return (v != nullptr && v->isString()) ? v->strVal : def;
    }

    double getNumber(const std::string& key, const double def = 0.0) const {
        const JsonValue* v = get(key);
        return (v != nullptr && v->isNumber()) ? v->numVal : def;
    }

    int64_t getInt64(const std::string& key, const int64_t def = 0) const {
        const JsonValue* v = get(key);
        return (v != nullptr && v->isNumber()) ? static_cast<int64_t>(std::llround(v->numVal)) : def;
    }
};

// --- String & JSON Utilities (defined in media_art.cpp) ---
std::string toLowerAscii(std::string s);
std::string hexHash64(const std::string& s);
std::string urlEncode(const std::string& s);
bool isDigitsOnly(const std::string& s);
bool isValidReleaseYear(int y);
std::string jsonEscape(const std::string& s);
bool parseJsonBytes(const std::vector<uint8_t>& bytes, JsonValue& out);

// --- Disk Index & Cache Helpers (defined in media_art.cpp) ---
int64_t nowEpochSeconds();
std::filesystem::path assetDirFor(
        const std::string& provider, const std::string& mediaType, const std::string& mediaId);
std::string episodeStillFilename(int season, int episode);
CachedIndexEntry readIndexEntry(const std::string& cacheKey);
void writeIndexEntry(const std::string& cacheKey, const CachedIndexEntry& entry);
bool tryLoadCachedPng(const std::filesystem::path& pngPath, platform::RgbaBitmap& out, int maxDim);
bool tryLoadCachedAssetForEntry(
        const CachedIndexEntry& entry,
        const ParsedMediaQuery& query,
        MediaArtMode mode,
        platform::RgbaBitmap& out,
        int maxDim,
        int targetW = kCardW,
        int targetH = kCardH,
        const std::filesystem::path& sourceVideoPath = {},
        const std::function<bool()>& isCancelled = {});

// --- Image Compositing & Aspect Fitting (defined in media_art_compositor.cpp) ---
std::vector<uint8_t> coverCropResizeRgba(
        const uint8_t* src, int srcW, int srcH, int dstW, int dstH);
void boxBlurSeparableRgba(std::vector<uint8_t>& rgba, int w, int h, int radius);
void boxBlurAlpha(std::vector<uint8_t>& alpha, int w, int h, int radius);
platform::RgbaBitmap fitImageToMaxDim(const LoadedImage& img, int maxDim);
void computeDimsForAspect(float targetAr, int maxDim, int& outW, int& outH);
void fitBitmapToTargetAspect(platform::RgbaBitmap& bmp, float targetAr, int maxDim);
bool computeBottomIsLightForRgba(
        const uint8_t* rgba, int w, int h, uint8_t bgR, uint8_t bgG, uint8_t bgB);

}  // namespace media_art::detail
