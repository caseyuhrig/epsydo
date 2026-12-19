#include "settings.h"

#include "platform.h"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <string>

namespace {

std::string trimWhitespace(std::string s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) {
        s.erase(s.begin());
    }
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) {
        s.pop_back();
    }
    return s;
}

}  // namespace

std::filesystem::path SettingsStore::filePath() {
    return platform::epsydoHomeDir() / "settings.ini";
}

AppSettings SettingsStore::load() {
    AppSettings s;
    std::ifstream in(filePath());
    if (!in) return s;

    std::string line;
    while (std::getline(in, line)) {
        line = trimWhitespace(std::move(line));
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string key = trimWhitespace(line.substr(0, eq));
        const std::string val = trimWhitespace(line.substr(eq + 1));
        if (key == "sort_order") {
            if (val == "name" || val == "1") s.sortOrder = 1;
            else s.sortOrder = 0;
        } else if (key == "thumb_cell_size") {
            const int parsed = std::atoi(val.c_str());
            if (parsed >= 96 && parsed <= 384) s.thumbCellSize = parsed;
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
    return s;
}

bool SettingsStore::save(const AppSettings& s) {
    const std::filesystem::path dir = platform::epsydoHomeDir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);

    const std::filesystem::path path = filePath();
    std::filesystem::path tmpPath = path;
    tmpPath += ".tmp";
    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << "sort_order=" << (s.sortOrder == 1 ? "name" : "last_modified") << "\n";
        out << "thumb_cell_size=" << std::clamp(s.thumbCellSize, 96, 384) << "\n";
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
        out.flush();
        if (!out) {
            std::filesystem::remove(tmpPath, ec);
            return false;
        }
    }
    return platform::replaceFileAtomic(tmpPath, path);
}
