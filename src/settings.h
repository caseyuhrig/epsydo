#pragma once

#include <filesystem>

struct AppSettings {
    int sortOrder = 0;            // 0 = LastModified, 1 = Name
    int thumbCellSize = 216;      // 96..384 px
    int viewSizeMode = 0;         // 0 = Fit80, 1 = Fullscreen, 2 = Actual
    bool blackBackground = false;
    int slideshowIntervalMs = 4000;
    bool slideshowShuffle = false;
    bool hudPinned = false;
    bool explorerChromeVisible = true;
    bool thumbCaptionsVisible = true;
    bool thumbGalleryMode = false;  // false = Uniform Grid, true = Justified Gallery (true aspect ratios)
    int navPaneWidthDip = 232;
};

class SettingsStore {
public:
    static std::filesystem::path filePath();
    static AppSettings load();
    static bool save(const AppSettings& settings);
};
