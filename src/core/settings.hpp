#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <string>

struct AppSettings {
    int sortOrder = 0;            // 0 = LastModified, 1 = Name
    bool sortAscending = false;   // false = Descending (newest / Z-A), true = Ascending (oldest / A-Z)
    int thumbCellSize = 216;      // 96..512 px
    int viewSizeMode = 0;         // 0 = Fit80, 1 = Fullscreen, 2 = Actual
    bool blackBackground = false;
    int slideshowIntervalMs = 4000;
    bool slideshowShuffle = false;
    bool hudPinned = false;
    bool explorerChromeVisible = true;
    bool thumbCaptionsVisible = true;
    bool thumbGalleryMode = false;  // false = Uniform Grid, true = Justified Gallery (true aspect ratios)
    bool useMoviePosters = false;   // false = 16:9 widescreen media cards (default), true = vertical movie posters
    bool onlineMediaArt = true;     // true = fetch online movie/TV artwork for verified titles, false = local only
    int navPaneWidthDip = 232;
};

struct FolderSettingsEntry {
    std::string displayPath;         // Human-readable folder path (e.g. F:\Downloads)
    std::string profile = "normal";  // Base defaults profile name (e.g. "normal", future "media", "data")
    AppSettings settings;
};

struct SettingsConfig {
    static constexpr const char* kDefaultProfileNormal = "normal";
    static constexpr int kDefaultAudioHoverVolume = 20;  // 0..100 (gentle low default)

    // Active default profile name used when a folder has no explicit profile/entry yet.
    std::string defaultProfile = kDefaultProfileNormal;

    // Global audio hover-preview volume percentage (0..100), persisted under [app].
    int audioHoverVolume = kDefaultAudioHoverVolume;

    // Optional global TMDB API key (v3 API key or v4 Read Access Token), persisted under [app].
    std::string tmdbApiKey;

    // Named default profiles: [defaults.normal] is always present; additional profiles such as
    // [defaults.media] or [defaults.data] are preserved and selectable per folder via `profile=...`.
    std::map<std::string, AppSettings> defaults;

    // Per-folder independent settings keyed by normalized canonical folder path (case-insensitive on Windows).
    std::map<std::string, FolderSettingsEntry> folders;
};

class SettingsStore {
public:
    static std::filesystem::path filePath();

    // Resolves effective settings for folderPath:
    //   1. Exact [folder "<path>"] entry if present
    //   2. Otherwise [defaults.<fallbackProfile>] (or [defaults.<defaultProfile>] -> [defaults.normal])
    static AppSettings loadForFolder(
            const std::filesystem::path& folderPath,
            const std::string& fallbackProfile = {});

    // Saves all settings independently for folderPath (merging with latest disk config so concurrent
    // windows never clobber each other's folder entries). If folderPath is empty, updates the default profile.
    static bool saveForFolder(
            const std::filesystem::path& folderPath,
            const AppSettings& settings,
            const std::string& profile = {});

    // Atomically loads the latest folder settings from disk, applies `mutator` to patch only the
    // changed field(s), and saves back — so concurrent Explorer and Image Viewer windows on the
    // same folder never overwrite each other's unrelated choices.
    static bool updateForFolder(
            const std::filesystem::path& folderPath,
            const std::function<void(AppSettings&)>& mutator,
            const std::string& profile = {});

    // Global audio hover-preview volume (0..100) stored in [app].
    static int loadAudioHoverVolume();
    static bool saveAudioHoverVolume(int volumePercent);

    // Optional global TMDB API key (falls back to EPSYDO_TMDB_API_KEY / TMDB_API_KEY env vars if unset).
    static std::string loadTmdbApiKey();
    static bool saveTmdbApiKey(const std::string& apiKey);
};
