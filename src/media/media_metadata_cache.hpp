#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>

// Process-wide bounded cache of probed media metadata (aspect ratios, dominant color
// bitmasks, and resolved official media titles) shared across windows.
struct MediaMetadataCache {
    static constexpr size_t MAX_ENTRIES = 50000;

    std::unordered_map<std::string, float> aspectRatios;
    std::unordered_map<std::string, uint16_t> colorMasks;
    std::unordered_map<std::string, std::string> mediaTitles;

    void setAspectRatio(const std::string& key, const float ar) {
        if (key.empty()) return;
        if (aspectRatios.size() >= MAX_ENTRIES && aspectRatios.find(key) == aspectRatios.end()) {
            aspectRatios.clear();
        }
        aspectRatios[key] = ar;
    }

    void setColorMask(const std::string& key, const uint16_t mask) {
        if (key.empty() || mask == 0) return;
        if (colorMasks.size() >= MAX_ENTRIES && colorMasks.find(key) == colorMasks.end()) {
            colorMasks.clear();
        }
        colorMasks[key] = mask;
    }

    void setMediaTitle(const std::string& cacheKey, const std::string& officialTitle) {
        if (cacheKey.empty() || officialTitle.empty()) return;
        if (mediaTitles.size() >= MAX_ENTRIES && mediaTitles.find(cacheKey) == mediaTitles.end()) {
            mediaTitles.clear();
        }
        mediaTitles[cacheKey] = officialTitle;
    }

    void erasePath(const std::string& pathKey) {
        if (pathKey.empty()) return;
        aspectRatios.erase(pathKey);
        colorMasks.erase(pathKey);
    }
};
