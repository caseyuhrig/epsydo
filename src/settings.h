#pragma once

#include <filesystem>
#include <map>
#include <string>

struct AppSettings {
    int sortOrder = 0;            // 0 = LastModified, 1 = Name
    int thumbCellSize = 216;      // 96..512 px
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

struct FolderSettingsEntry {
    std::string displayPath;         // Human-readable folder path (e.g. F:\Downloads)
    std::string profile = "normal";  // Base defaults profile name (e.g. "normal", future "media", "data")
    AppSettings settings;
};

struct SettingsConfig {
    static constexpr const char* kDefaultProfileNormal = "normal";

    // Active default profile name used when a folder has no explicit profile/entry yet.
    std::string defaultProfile = kDefaultProfileNormal;

    // Named default profiles: [defaults.normal] is always present; additional profiles such as
    // [defaults.media] or [defaults.data] are preserved and selectable per folder via `profile=...`.
    std::map<std::string, AppSettings> defaults;

    // Per-folder independent settings keyed by normalized canonical folder path (case-insensitive on Windows).
    std::map<std::string, FolderSettingsEntry> folders;
};

class SettingsStore {
public:
    static std::filesystem::path filePath();

    // Returns a canonical lookup key for a folder path (normalized slashes, trailing slash stripped
    // except roots, lowercased on Windows).
    static std::string normalizeFolderKey(const std::filesystem::path& folderPath);

    // Returns a clean human-readable display path for [folder "<path>"] headers.
    static std::string formatFolderDisplayPath(const std::filesystem::path& folderPath);

    // Loads the full config (all [defaults.<name>] profiles + all [folder "..."] entries).
    // Automatically migrates legacy flat key=value settings.ini files into [defaults.normal].
    static SettingsConfig loadConfig();
    static bool saveConfig(const SettingsConfig& config);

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

    // Saves/updates a named defaults profile (e.g. "normal", "media", "data").
    static bool saveDefaultProfile(const std::string& profileName, const AppSettings& settings);

    // Convenience wrappers operating on the active default profile ("normal").
    static AppSettings load();
    static bool save(const AppSettings& settings);
};
