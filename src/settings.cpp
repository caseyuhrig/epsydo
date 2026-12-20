#include "settings.h"

#include "platform.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

std::mutex& settingsIoMutex() {
    static std::mutex m;
    return m;
}

std::string trimWhitespace(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    return s;
}

std::string utf8FromPath(const std::filesystem::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::string sanitizeProfileName(std::string name) {
    name = trimWhitespace(std::move(name));
    std::string out;
    out.reserve(name.size());
    for (unsigned char ch : name) {
        if (std::isalnum(ch) || ch == '_' || ch == '-') {
            out.push_back(static_cast<char>(std::tolower(ch)));
        }
    }
    return out.empty() ? std::string(SettingsConfig::kDefaultProfileNormal) : out;
}

std::string cleanFolderPathString(std::string raw) {
    raw = trimWhitespace(std::move(raw));
    if (raw.empty()) return {};

    // Strip any accidental quotes (Windows paths cannot contain '"').
    raw.erase(std::remove(raw.begin(), raw.end(), '"'), raw.end());
    if (raw.empty()) return {};

#ifdef _WIN32
    for (char& ch : raw) {
        if (ch == '/') ch = '\\';
    }
    // Collapse duplicate backslashes except leading UNC prefix ("\\server\share").
    std::string collapsed;
    collapsed.reserve(raw.size());
    const bool isUnc = raw.size() >= 2 && raw[0] == '\\' && raw[1] == '\\';
    size_t startIdx = 0;
    if (isUnc) {
        collapsed = "\\\\";
        startIdx = 2;
        while (startIdx < raw.size() && raw[startIdx] == '\\') startIdx++;
    }
    for (size_t i = startIdx; i < raw.size(); i++) {
        if (raw[i] == '\\' && !collapsed.empty() && collapsed.back() == '\\') {
            continue;
        }
        collapsed.push_back(raw[i]);
    }
    raw = std::move(collapsed);

    // Strip trailing backslashes except drive roots ("C:\") and bare UNC prefix.
    while (raw.size() > 1 && raw.back() == '\\') {
        if (raw.size() == 3 && std::isalpha(static_cast<unsigned char>(raw[0])) && raw[1] == ':') {
            break;  // Keep "C:\"
        }
        if (isUnc && raw.size() == 2) {
            break;
        }
        raw.pop_back();
    }
    // Normalize bare drive letter ("C:") to "C:\".
    if (raw.size() == 2 && std::isalpha(static_cast<unsigned char>(raw[0])) && raw[1] == ':') {
        raw.push_back('\\');
    }
#else
    while (raw.size() > 1 && raw.back() == '/') {
        raw.pop_back();
    }
#endif
    return raw;
}

std::string normalizeFolderKeyFromString(const std::string& raw) {
    std::string cleaned = cleanFolderPathString(raw);
    if (cleaned.empty()) return {};
#ifdef _WIN32
    for (char& ch : cleaned) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
#endif
    return cleaned;
}

void applySettingKeyValue(AppSettings& s, const std::string& key, const std::string& val) {
    if (key == "sort_order") {
        if (val == "name" || val == "1") s.sortOrder = 1;
        else s.sortOrder = 0;
    } else if (key == "thumb_cell_size") {
        const int parsed = std::atoi(val.c_str());
        if (parsed >= 96 && parsed <= 512) s.thumbCellSize = parsed;
    } else if (key == "view_size_mode") {
        if (val == "fullscreen" || val == "1") s.viewSizeMode = 1;
        else if (val == "actual" || val == "2") s.viewSizeMode = 2;
        else s.viewSizeMode = 0;
    } else if (key == "black_background") {
        s.blackBackground = (val == "1" || val == "true");
    } else if (key == "slideshow_interval_ms") {
        const int parsed = std::atoi(val.c_str());
        if (parsed >= 500 && parsed <= 60000) s.slideshowIntervalMs = parsed;
    } else if (key == "slideshow_shuffle") {
        s.slideshowShuffle = (val == "1" || val == "true");
    } else if (key == "hud_pinned") {
        s.hudPinned = (val == "1" || val == "true");
    } else if (key == "explorer_chrome") {
        s.explorerChromeVisible = (val == "1" || val == "true");
    } else if (key == "thumb_captions") {
        s.thumbCaptionsVisible = (val == "1" || val == "true");
    } else if (key == "thumb_gallery_mode") {
        s.thumbGalleryMode = (val == "1" || val == "true");
    } else if (key == "nav_pane_width") {
        const int parsed = std::atoi(val.c_str());
        if (parsed >= 140 && parsed <= 520) s.navPaneWidthDip = parsed;
    }
}

void writeAppSettingsBody(std::ostream& out, const AppSettings& s) {
    out << "sort_order=" << (s.sortOrder == 1 ? "name" : "last_modified") << "\n";
    out << "thumb_cell_size=" << std::clamp(s.thumbCellSize, 96, 512) << "\n";
    out << "view_size_mode="
        << (s.viewSizeMode == 1 ? "fullscreen" : (s.viewSizeMode == 2 ? "actual" : "fit80")) << "\n";
    out << "black_background=" << (s.blackBackground ? "1" : "0") << "\n";
    out << "slideshow_interval_ms=" << std::clamp(s.slideshowIntervalMs, 500, 60000) << "\n";
    out << "slideshow_shuffle=" << (s.slideshowShuffle ? "1" : "0") << "\n";
    out << "hud_pinned=" << (s.hudPinned ? "1" : "0") << "\n";
    out << "explorer_chrome=" << (s.explorerChromeVisible ? "1" : "0") << "\n";
    out << "thumb_captions=" << (s.thumbCaptionsVisible ? "1" : "0") << "\n";
    out << "thumb_gallery_mode=" << (s.thumbGalleryMode ? "1" : "0") << "\n";
    out << "nav_pane_width=" << std::clamp(s.navPaneWidthDip, 140, 520) << "\n";
}

const AppSettings& resolveProfileSettings(const SettingsConfig& cfg, const std::string& profileName) {
    static const AppSettings kFallback{};
    if (!profileName.empty()) {
        if (const auto it = cfg.defaults.find(sanitizeProfileName(profileName)); it != cfg.defaults.end()) {
            return it->second;
        }
    }
    if (!cfg.defaultProfile.empty()) {
        if (const auto it = cfg.defaults.find(cfg.defaultProfile); it != cfg.defaults.end()) {
            return it->second;
        }
    }
    if (const auto it = cfg.defaults.find(SettingsConfig::kDefaultProfileNormal); it != cfg.defaults.end()) {
        return it->second;
    }
    return kFallback;
}

SettingsConfig loadConfigUnlocked() {
    SettingsConfig cfg;
    cfg.defaultProfile = SettingsConfig::kDefaultProfileNormal;
    cfg.defaults[SettingsConfig::kDefaultProfileNormal] = AppSettings{};

    std::ifstream in(SettingsStore::filePath());
    if (!in) return cfg;

    struct RawSection {
        enum class Kind { LegacyRoot, App, DefaultsProfile, Folder } kind = Kind::LegacyRoot;
        std::string name;  // profile name or raw folder path
        std::vector<std::pair<std::string, std::string>> kv;
    };

    std::vector<RawSection> sections;
    sections.push_back({RawSection::Kind::LegacyRoot, {}, {}});

    std::string line;
    while (std::getline(in, line)) {
        line = trimWhitespace(std::move(line));
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;

        if (line.front() == '[' && line.back() == ']' && line.size() >= 3) {
            const std::string header = trimWhitespace(line.substr(1, line.size() - 2));
            std::string lowerHeader = header;
            for (char& ch : lowerHeader) {
                ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
            }

            if (lowerHeader == "app") {
                sections.push_back({RawSection::Kind::App, {}, {}});
            } else if (lowerHeader == "defaults") {
                sections.push_back({RawSection::Kind::DefaultsProfile, SettingsConfig::kDefaultProfileNormal, {}});
            } else if (lowerHeader.rfind("defaults.", 0) == 0) {
                const std::string prof = sanitizeProfileName(header.substr(9));
                sections.push_back({RawSection::Kind::DefaultsProfile, prof, {}});
            } else if (lowerHeader.rfind("folder ", 0) == 0 || lowerHeader.rfind("folder\t", 0) == 0) {
                std::string arg = trimWhitespace(header.substr(6));
                if (arg.size() >= 2 && arg.front() == '"' && arg.back() == '"') {
                    arg = arg.substr(1, arg.size() - 2);
                }
                sections.push_back({RawSection::Kind::Folder, arg, {}});
            } else if (lowerHeader.rfind("folder.", 0) == 0) {
                const std::string arg = trimWhitespace(header.substr(7));
                sections.push_back({RawSection::Kind::Folder, arg, {}});
            } else {
                // Unknown future section: ignore its keys cleanly without corrupting current section.
                sections.push_back({RawSection::Kind::App, "__ignored__", {}});
            }
            continue;
        }

        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trimWhitespace(line.substr(0, eq));
        const std::string val = trimWhitespace(line.substr(eq + 1));
        if (!key.empty()) {
            sections.back().kv.emplace_back(key, val);
        }
    }

    // Pass 1: Load [app], legacy root keys, and all [defaults.<profile>] sections first so folder
    // entries can inherit cleanly regardless of section ordering in the file.
    for (const RawSection& sec : sections) {
        if (sec.kind == RawSection::Kind::App && sec.name.empty()) {
            for (const auto& [k, v] : sec.kv) {
                if (k == "default_profile") {
                    cfg.defaultProfile = sanitizeProfileName(v);
                }
            }
        } else if (sec.kind == RawSection::Kind::LegacyRoot) {
            AppSettings& normal = cfg.defaults[SettingsConfig::kDefaultProfileNormal];
            for (const auto& [k, v] : sec.kv) {
                applySettingKeyValue(normal, k, v);
            }
        } else if (sec.kind == RawSection::Kind::DefaultsProfile) {
            AppSettings& prof = cfg.defaults[sec.name];
            for (const auto& [k, v] : sec.kv) {
                applySettingKeyValue(prof, k, v);
            }
        }
    }

    if (cfg.defaults.find(cfg.defaultProfile) == cfg.defaults.end()) {
        cfg.defaultProfile = SettingsConfig::kDefaultProfileNormal;
    }

    // Pass 2: Load per-folder [folder "<path>"] entries, inheriting base defaults from their profile.
    for (const RawSection& sec : sections) {
        if (sec.kind != RawSection::Kind::Folder) continue;
        const std::string displayPath = cleanFolderPathString(sec.name);
        const std::string key = normalizeFolderKeyFromString(displayPath);
        if (key.empty()) continue;

        std::string profile = cfg.defaultProfile;
        for (const auto& [k, v] : sec.kv) {
            if (k == "profile") {
                profile = sanitizeProfileName(v);
            }
        }

        FolderSettingsEntry entry;
        entry.displayPath = displayPath;
        entry.profile = profile;
        entry.settings = resolveProfileSettings(cfg, profile);
        for (const auto& [k, v] : sec.kv) {
            if (k == "profile") continue;
            applySettingKeyValue(entry.settings, k, v);
        }
        cfg.folders[key] = std::move(entry);
    }

    return cfg;
}

bool saveConfigUnlocked(const SettingsConfig& inputCfg) {
    SettingsConfig cfg = inputCfg;
    if (cfg.defaults.find(SettingsConfig::kDefaultProfileNormal) == cfg.defaults.end()) {
        cfg.defaults[SettingsConfig::kDefaultProfileNormal] = AppSettings{};
    }
    cfg.defaultProfile = sanitizeProfileName(cfg.defaultProfile);
    if (cfg.defaults.find(cfg.defaultProfile) == cfg.defaults.end()) {
        cfg.defaultProfile = SettingsConfig::kDefaultProfileNormal;
    }

    const std::filesystem::path dir = platform::epsydoHomeDir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    const std::filesystem::path path = SettingsStore::filePath();
    std::filesystem::path tmpPath = path;
    tmpPath += ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) return false;

        out << "# epsydo configuration\n";
        out << "# Default profiles live under [defaults.<name>] (e.g. normal, media, data).\n";
        out << "# Per-folder settings live under [folder \"<path>\"].\n\n";

        out << "[app]\n";
        out << "default_profile=" << cfg.defaultProfile << "\n\n";

        // Always emit [defaults.normal] first for readability, then any additional named profiles.
        out << "[defaults." << SettingsConfig::kDefaultProfileNormal << "]\n";
        writeAppSettingsBody(out, cfg.defaults.at(SettingsConfig::kDefaultProfileNormal));
        for (const auto& [name, s] : cfg.defaults) {
            if (name == SettingsConfig::kDefaultProfileNormal) continue;
            out << "\n[defaults." << sanitizeProfileName(name) << "]\n";
            writeAppSettingsBody(out, s);
        }

        for (const auto& [key, entry] : cfg.folders) {
            const std::string display = cleanFolderPathString(entry.displayPath.empty() ? key : entry.displayPath);
            if (display.empty()) continue;
            out << "\n[folder \"" << display << "\"]\n";
            out << "profile=" << sanitizeProfileName(entry.profile) << "\n";
            writeAppSettingsBody(out, entry.settings);
        }

        out.flush();
        if (!out) {
            std::filesystem::remove(tmpPath, ec);
            return false;
        }
    }
    return platform::replaceFileAtomic(tmpPath, path);
}

}  // namespace

std::filesystem::path SettingsStore::filePath() {
    return platform::epsydoHomeDir() / "settings.ini";
}

std::string SettingsStore::formatFolderDisplayPath(const std::filesystem::path& folderPath) {
    if (folderPath.empty()) return {};
    const std::filesystem::path norm = folderPath.is_absolute()
            ? folderPath.lexically_normal()
            : std::filesystem::absolute(folderPath).lexically_normal();
    return cleanFolderPathString(utf8FromPath(norm));
}

std::string SettingsStore::normalizeFolderKey(const std::filesystem::path& folderPath) {
    if (folderPath.empty()) return {};
    return normalizeFolderKeyFromString(formatFolderDisplayPath(folderPath));
}

SettingsConfig SettingsStore::loadConfig() {
    const std::lock_guard<std::mutex> lock(settingsIoMutex());
    return loadConfigUnlocked();
}

bool SettingsStore::saveConfig(const SettingsConfig& config) {
    const std::lock_guard<std::mutex> lock(settingsIoMutex());
    return saveConfigUnlocked(config);
}

AppSettings SettingsStore::loadForFolder(
        const std::filesystem::path& folderPath,
        const std::string& fallbackProfile) {
    const std::lock_guard<std::mutex> lock(settingsIoMutex());
    const SettingsConfig cfg = loadConfigUnlocked();
    const std::string key = normalizeFolderKey(folderPath);
    if (!key.empty()) {
        if (const auto it = cfg.folders.find(key); it != cfg.folders.end()) {
            return it->second.settings;
        }
    }
    return resolveProfileSettings(cfg, fallbackProfile);
}

bool SettingsStore::saveForFolder(
        const std::filesystem::path& folderPath,
        const AppSettings& settings,
        const std::string& profile) {
    const std::lock_guard<std::mutex> lock(settingsIoMutex());
    SettingsConfig cfg = loadConfigUnlocked();
    const std::string display = formatFolderDisplayPath(folderPath);
    const std::string key = normalizeFolderKeyFromString(display);
    if (key.empty()) {
        const std::string targetProf = profile.empty() ? cfg.defaultProfile : sanitizeProfileName(profile);
        cfg.defaults[targetProf] = settings;
        return saveConfigUnlocked(cfg);
    }

    std::string chosenProfile = cfg.defaultProfile;
    if (!profile.empty()) {
        chosenProfile = sanitizeProfileName(profile);
    } else if (const auto it = cfg.folders.find(key); it != cfg.folders.end() && !it->second.profile.empty()) {
        chosenProfile = sanitizeProfileName(it->second.profile);
    }

    FolderSettingsEntry entry;
    entry.displayPath = display;
    entry.profile = chosenProfile;
    entry.settings = settings;
    cfg.folders[key] = std::move(entry);
    return saveConfigUnlocked(cfg);
}

bool SettingsStore::saveDefaultProfile(const std::string& profileName, const AppSettings& settings) {
    const std::lock_guard<std::mutex> lock(settingsIoMutex());
    SettingsConfig cfg = loadConfigUnlocked();
    cfg.defaults[sanitizeProfileName(profileName)] = settings;
    return saveConfigUnlocked(cfg);
}

AppSettings SettingsStore::load() {
    const std::lock_guard<std::mutex> lock(settingsIoMutex());
    const SettingsConfig cfg = loadConfigUnlocked();
    return resolveProfileSettings(cfg, cfg.defaultProfile);
}

bool SettingsStore::save(const AppSettings& settings) {
    const std::lock_guard<std::mutex> lock(settingsIoMutex());
    SettingsConfig cfg = loadConfigUnlocked();
    cfg.defaults[cfg.defaultProfile] = settings;
    return saveConfigUnlocked(cfg);
}
