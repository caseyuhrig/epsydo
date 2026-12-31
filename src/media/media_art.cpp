#include "media/media_art.hpp"
#include "media/media_art_internal.hpp"
#include "media/media_art/media_art_provider.hpp"

#include "core/file_utils.hpp"
#include "media/image_io.hpp"
#include "core/logging.hpp"
#include "media/media_decode.hpp"
#include "platform/platform.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <unordered_set>
#include <utility>

namespace media_art {

namespace detail {

std::string toLowerAscii(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return s;
}

std::string trimAscii(std::string s) {
    auto isTrim = [](unsigned char c) {
        return std::isspace(c) || c == '-' || c == '_' || c == '.' || c == ':' || c == ',';
    };
    while (!s.empty() && isTrim(static_cast<unsigned char>(s.front()))) {
        s.erase(s.begin());
    }
    while (!s.empty() && isTrim(static_cast<unsigned char>(s.back()))) {
        s.pop_back();
    }
    return s;
}

std::string collapseSpaces(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    bool prevSpace = false;
    for (char ch : in) {
        const bool ws = (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n');
        if (ws) {
            if (!prevSpace && !out.empty()) {
                out.push_back(' ');
                prevSpace = true;
            }
        } else {
            out.push_back(ch);
            prevSpace = false;
        }
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

uint64_t fnv1a64(const std::string& s) {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ull;
    }
    return h;
}

std::string hexHash64(const std::string& s) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(fnv1a64(s)));
    return std::string(buf);
}

std::string urlEncode(const std::string& s) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() * 2u);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.append("%20");
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

// --- Lightweight self-contained JSON parser (handles TMDB & TVmaze responses cleanly) ---
class JsonParser {
public:
    explicit JsonParser(const std::string& src) : s_(src) {}

    bool parse(JsonValue& out) {
        skipWs();
        if (!parseValue(out, 0)) return false;
        skipWs();
        return pos_ == s_.size();
    }

private:
    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    void skipWs() {
        while (pos_ < s_.size() &&
               (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\r' || s_[pos_] == '\n')) {
            pos_++;
        }
    }

    bool parseHex4(uint32_t& out) {
        if (pos_ + 4 > s_.size()) return false;
        out = 0;
        for (int i = 0; i < 4; i++) {
            const char c = s_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<uint32_t>(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') out |= static_cast<uint32_t>(10 + c - 'A');
            else return false;
        }
        return true;
    }

    bool parseString(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        pos_++;
        out.clear();
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                const char e = s_[pos_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parseHex4(cp)) return false;
                        if (cp >= 0xD800u && cp <= 0xDBFFu &&
                            pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            uint32_t low = 0;
                            if (!parseHex4(low)) return false;
                            if (low >= 0xDC00u && low <= 0xDFFFu) {
                                cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                            }
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default: return false;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

    bool parseNumber(double& out) {
        const size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') pos_++;
        if (pos_ >= s_.size() || !std::isdigit(static_cast<unsigned char>(s_[pos_]))) return false;
        while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) pos_++;
        if (pos_ < s_.size() && s_[pos_] == '.') {
            pos_++;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) pos_++;
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            pos_++;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) pos_++;
            while (pos_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[pos_]))) pos_++;
        }
        const std::string sub = s_.substr(start, pos_ - start);
        char* endPtr = nullptr;
        out = std::strtod(sub.c_str(), &endPtr);
        return endPtr != sub.c_str();
    }

    bool parseValue(JsonValue& out, const int depth) {
        if (depth > 32) return false;
        skipWs();
        if (pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '"') {
            out.type = JsonValue::Type::String;
            return parseString(out.strVal);
        }
        if (c == '{') {
            pos_++;
            out.type = JsonValue::Type::Object;
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == '}') {
                pos_++;
                return true;
            }
            for (;;) {
                skipWs();
                std::string key;
                if (!parseString(key)) return false;
                skipWs();
                if (pos_ >= s_.size() || s_[pos_] != ':') return false;
                pos_++;
                JsonValue val;
                if (!parseValue(val, depth + 1)) return false;
                out.objVal[std::move(key)] = std::move(val);
                skipWs();
                if (pos_ >= s_.size()) return false;
                if (s_[pos_] == '}') {
                    pos_++;
                    return true;
                }
                if (s_[pos_] != ',') return false;
                pos_++;
            }
        }
        if (c == '[') {
            pos_++;
            out.type = JsonValue::Type::Array;
            skipWs();
            if (pos_ < s_.size() && s_[pos_] == ']') {
                pos_++;
                return true;
            }
            for (;;) {
                JsonValue elem;
                if (!parseValue(elem, depth + 1)) return false;
                out.arrVal.push_back(std::move(elem));
                skipWs();
                if (pos_ >= s_.size()) return false;
                if (s_[pos_] == ']') {
                    pos_++;
                    return true;
                }
                if (s_[pos_] != ',') return false;
                pos_++;
            }
        }
        if (s_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out.type = JsonValue::Type::Bool;
            out.boolVal = true;
            return true;
        }
        if (s_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out.type = JsonValue::Type::Bool;
            out.boolVal = false;
            return true;
        }
        if (s_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out.type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            out.type = JsonValue::Type::Number;
            return parseNumber(out.numVal);
        }
        return false;
    }

    const std::string& s_;
    size_t pos_ = 0;
};

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8u);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out.append("\\\""); break;
            case '\\': out.append("\\\\"); break;
            case '\n': out.append("\\n"); break;
            case '\r': out.append("\\r"); break;
            case '\t': out.append("\\t"); break;
            default:
                if (c < 0x20u) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                    out.append(buf);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

bool parseJsonBytes(const std::vector<uint8_t>& bytes, JsonValue& out) {
    if (bytes.empty()) return false;
    const std::string text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    JsonParser parser(text);
    return parser.parse(out);
}

// --- Filename & Folder Title Parsing ---
bool isDigitsOnly(const std::string& s) {
    if (s.empty()) return false;
    for (unsigned char c : s) {
        if (!std::isdigit(c)) return false;
    }
    return true;
}

bool isValidReleaseYear(const int y) {
    return y >= 1900 && y <= 2035;
}

bool isReleaseStopToken(const std::string& lowerTok) {
    static const std::unordered_set<std::string> kStopTokens = {
        "2160p", "1080p", "1080i", "720p", "576p", "480p", "360p", "4k", "8k", "uhd",
        "bluray", "blu-ray", "bdrip", "brrip", "webrip", "web-dl", "webdl", "hdrip",
        "dvdrip", "hdtv", "pdtv", "remux", "cam", "ts", "hdts", "telesync", "screener",
        "x264", "x265", "h264", "h265", "hevc", "avc", "av1", "xvid", "divx", "vp9",
        "10bit", "8bit", "hdr", "hdr10", "hdr10plus", "dv", "dovi", "dolby", "atmos",
        "dts", "dts-hd", "truehd", "aac", "ac3", "eac3", "dd5", "ddp5", "ddp", "flac",
        "mp3", "opus", "5.1", "7.1", "2.0", "proper", "repack", "internal", "extended",
        "unrated", "remastered", "imax", "directors", "theatrical", "uncut", "complete",
        "multi", "dual", "dubbed", "subbed", "yify", "yts", "rarbg", "evo", "sparks",
        "amzn", "nf", "dsnp", "hmax", "atvp", "hulu", "web",
    };
    return kStopTokens.find(lowerTok) != kStopTokens.end();
}

bool isNonMovieStem(const std::string& lowerStem) {
    if (lowerStem.size() < 2) return true;
    // Camera / phone / drone / screen-capture prefixes.
    static const char* const kPrefixes[] = {
        "img_", "img-", "vid_", "vid-", "pxl_", "dji_", "dsc_", "dscn", "mov_", "mvi_",
        "gopr", "gx01", "gh01", "mah0", "c00", "clip", "screen recording", "screen_recording",
        "screenrecording", "recording", "capture", "replay_", "desktop ", "desktop_",
        "whatsapp video", "signal-", "trim.", "edited_", "export_", "render_", "untitled",
        "sample", "trailer", "teaser", "preview", "test", "bandicam", "obs_", "shadowplay",
        "vlc-record", "win_", "wp_", "202", "201", "199", "200",
    };
    for (const char* p : kPrefixes) {
        const size_t len = std::strlen(p);
        if (lowerStem.rfind(p, 0) == 0) {
            // Allow movie titles starting with a year like "2001 a space odyssey" or "1917"
            if ((p[0] >= '1' && p[0] <= '2')) {
                // Reject date-stamped recordings like 2024-05-12_14-30-00 or 20240512_143000
                if (lowerStem.size() >= 8 &&
                    ((lowerStem[4] == '-' || lowerStem[4] == '_') ||
                     (std::isdigit(static_cast<unsigned char>(lowerStem[4])) &&
                      std::isdigit(static_cast<unsigned char>(lowerStem[5])) &&
                      std::isdigit(static_cast<unsigned char>(lowerStem[6])) &&
                      std::isdigit(static_cast<unsigned char>(lowerStem[7]))))) {
                    return true;
                }
                continue;
            }
            return true;
        }
    }

    // Reject full calendar date stamps (YYYY-MM-DD, YYYY_MM_DD, YYYYMMDD, MM-DD-YYYY) anywhere
    // in the filename so personal recordings / meeting exports are never mistaken for movies.
    auto containsCalendarDateStamp = [](const std::string& str) -> bool {
        const size_t n = str.size();
        auto isDig = [&](const size_t idx) {
            return idx < n && std::isdigit(static_cast<unsigned char>(str[idx])) != 0;
        };
        auto isSep = [&](const size_t idx) {
            return idx < n && (str[idx] == '-' || str[idx] == '_' || str[idx] == '.');
        };
        for (size_t i = 0; i + 7 < n; i++) {
            const bool boundBefore = (i == 0 || !std::isalnum(static_cast<unsigned char>(str[i - 1])));
            if (!boundBefore) continue;
            // YYYY-MM-DD / YYYY_MM_DD / YYYY.MM.DD
            if (i + 9 < n &&
                isDig(i) && isDig(i + 1) && isDig(i + 2) && isDig(i + 3) &&
                isSep(i + 4) && isDig(i + 5) && isDig(i + 6) &&
                isSep(i + 7) && isDig(i + 8) && isDig(i + 9)) {
                const int y = std::atoi(str.substr(i, 4).c_str());
                const int m = std::atoi(str.substr(i + 5, 2).c_str());
                const int d = std::atoi(str.substr(i + 8, 2).c_str());
                if (y >= 1990 && y <= 2099 && m >= 1 && m <= 12 && d >= 1 && d <= 31) return true;
            }
            // MM-DD-YYYY / DD-MM-YYYY
            if (i + 9 < n &&
                isDig(i) && isDig(i + 1) && isSep(i + 2) &&
                isDig(i + 3) && isDig(i + 4) && isSep(i + 5) &&
                isDig(i + 6) && isDig(i + 7) && isDig(i + 8) && isDig(i + 9)) {
                const int y = std::atoi(str.substr(i + 6, 4).c_str());
                if (y >= 1990 && y <= 2099) return true;
            }
            // YYYYMMDD (8 consecutive digits)
            if (isDig(i) && isDig(i + 1) && isDig(i + 2) && isDig(i + 3) &&
                isDig(i + 4) && isDig(i + 5) && isDig(i + 6) && isDig(i + 7) &&
                (i + 8 == n || !std::isdigit(static_cast<unsigned char>(str[i + 8])))) {
                const int y = std::atoi(str.substr(i, 4).c_str());
                const int m = std::atoi(str.substr(i + 4, 2).c_str());
                const int d = std::atoi(str.substr(i + 6, 2).c_str());
                if (y >= 1990 && y <= 2099 && m >= 1 && m <= 12 && d >= 1 && d <= 31) return true;
            }
        }
        return false;
    };
    if (containsCalendarDateStamp(lowerStem)) return true;

    // Reject pure numbers, short hex hashes, or generic names.
    static const std::unordered_set<std::string> kGeneric = {
        "movie", "video", "film", "feature", "main", "disc1", "disc2", "cd1", "cd2",
        "part1", "part2", "episode", "trailer", "sample", "extras", "bonus",
    };
    if (kGeneric.find(lowerStem) != kGeneric.end()) return true;

    int letters = 0;
    int hexChars = 0;
    for (unsigned char c : lowerStem) {
        if (std::isalpha(c)) letters++;
        if (std::isxdigit(c)) hexChars++;
    }
    if (letters < 2) return true;
    // Long pure-hex hashes (MD5/SHA/UUID-ish) with no spaces.
    if (lowerStem.size() >= 16 && lowerStem.find(' ') == std::string::npos &&
        hexChars == static_cast<int>(lowerStem.size())) {
        return true;
    }
    return false;
}

bool isIgnoredFolderName(const std::string& lowerName) {
    static const std::unordered_set<std::string> kIgnored = {
        "downloads", "documents", "desktop", "pictures", "photos", "images", "videos", "movies",
        "tv", "tv shows", "shows", "series", "music", "audio", "media", "plex", "jellyfin",
        "windows", "users", "program files", "program files (x86)", "appdata", "temp", "tmp",
        "src", "build", "bin", "lib", "assets", "tests", "docs", "scripts", "node_modules",
        ".git", "extras", "featurettes", "deleted scenes", "behind the scenes", "interviews",
        "trailers", "shorts", "subtitles", "subs", "sample", "samples", "artwork", "thumbs",
        "new folder", "untitled", "backup", "backups", "archive", "misc", "other", "clips",
        "recordings", "captures", "screenshots", "camera roll", "saved pictures",
    };
    return kIgnored.find(lowerName) != kIgnored.end();
}

// Extracts Season number if folder name is "Season 1", "Season 02", "S01", "Series 3", etc.
std::optional<int> parseSeasonFolderNumber(const std::string& folderName) {
    const std::string low = toLowerAscii(trimAscii(folderName));
    auto parseTrailingNum = [&](size_t start) -> std::optional<int> {
        while (start < low.size() && (low[start] == ' ' || low[start] == '_' || low[start] == '.' || low[start] == '-')) {
            start++;
        }
        if (start >= low.size()) return std::nullopt;
        size_t end = start;
        while (end < low.size() && std::isdigit(static_cast<unsigned char>(low[end]))) end++;
        if (end == start || end - start > 3) return std::nullopt;
        // Allow trailing spaces only.
        for (size_t i = end; i < low.size(); i++) {
            if (low[i] != ' ') return std::nullopt;
        }
        return std::atoi(low.substr(start, end - start).c_str());
    };
    if (low.rfind("season", 0) == 0) return parseTrailingNum(6);
    if (low.rfind("series", 0) == 0) return parseTrailingNum(6);
    if (low.size() >= 2 && low[0] == 's' && std::isdigit(static_cast<unsigned char>(low[1]))) {
        return parseTrailingNum(1);
    }
    return std::nullopt;
}

struct TvEpisodeMatch {
    bool found = false;
    size_t matchStart = 0;
    int season = 0;
    int episode = 0;
};

TvEpisodeMatch findTvEpisodeTag(const std::string& s) {
    const size_t n = s.size();
    for (size_t i = 0; i < n; i++) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        const bool boundaryBefore = (i == 0 || !std::isalnum(static_cast<unsigned char>(s[i - 1])));
        if (!boundaryBefore) continue;

        // S01E02 / s1e2 / S01.E02 / S01_E02
        if ((c == 's' || c == 'S') && i + 3 < n && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
            size_t j = i + 1;
            while (j < n && std::isdigit(static_cast<unsigned char>(s[j])) && (j - (i + 1)) < 3) j++;
            const int season = std::atoi(s.substr(i + 1, j - (i + 1)).c_str());
            size_t k = j;
            if (k < n && (s[k] == '.' || s[k] == '_' || s[k] == '-' || s[k] == ' ')) k++;
            if (k + 1 < n && (s[k] == 'e' || s[k] == 'E') && std::isdigit(static_cast<unsigned char>(s[k + 1]))) {
                size_t m = k + 1;
                while (m < n && std::isdigit(static_cast<unsigned char>(s[m])) && (m - (k + 1)) < 3) m++;
                const int ep = std::atoi(s.substr(k + 1, m - (k + 1)).c_str());
                if (season >= 0 && season <= 99 && ep >= 1 && ep <= 999) {
                    return {true, i, season, ep};
                }
            }
        }

        // 1x02 / 02x14
        if (std::isdigit(c)) {
            size_t j = i;
            while (j < n && std::isdigit(static_cast<unsigned char>(s[j])) && (j - i) < 2) j++;
            if (j < n && (s[j] == 'x' || s[j] == 'X') && j + 1 < n &&
                std::isdigit(static_cast<unsigned char>(s[j + 1]))) {
                size_t m = j + 1;
                while (m < n && std::isdigit(static_cast<unsigned char>(s[m])) && (m - (j + 1)) < 3) m++;
                const bool boundaryAfter = (m >= n || !std::isalnum(static_cast<unsigned char>(s[m])));
                if (boundaryAfter) {
                    const int season = std::atoi(s.substr(i, j - i).c_str());
                    const int ep = std::atoi(s.substr(j + 1, m - (j + 1)).c_str());
                    // Avoid resolution like 1920x1080 (already limited by <2 digits before x, and check <=50)
                    if (season >= 1 && season <= 50 && ep >= 1 && ep <= 999) {
                        return {true, i, season, ep};
                    }
                }
            }
        }
    }
    return {};
}

// Cleans a raw title string by stripping bracketed metadata, years, and release tokens.
// Optionally outputs extracted year and whether explicit media markers (year or release tokens) were found.
std::string cleanMediaTitleString(
        const std::string& raw,
        std::optional<int>& outYear,
        bool& outHasExplicitMarker) {
    outYear.reset();
    outHasExplicitMarker = false;
    if (raw.empty()) return {};

    // First strip leading website/group prefix like "[www.site.com] " or "[SubGroup] ".
    std::string s = raw;
    while (!s.empty() && s.front() == '[') {
        const size_t close = s.find(']');
        if (close == std::string::npos || close > 40) break;
        s = s.substr(close + 1);
        while (!s.empty() && (s.front() == ' ' || s.front() == '_' || s.front() == '.')) {
            s.erase(s.begin());
        }
    }

    // Check for explicit parenthesized or bracketed year like "(1999)" or "[2024]".
    size_t cutPos = s.size();
    for (size_t i = 0; i + 5 < s.size(); i++) {
        if ((s[i] == '(' || s[i] == '[') &&
            std::isdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isdigit(static_cast<unsigned char>(s[i + 2])) &&
            std::isdigit(static_cast<unsigned char>(s[i + 3])) &&
            std::isdigit(static_cast<unsigned char>(s[i + 4])) &&
            (s[i + 5] == ')' || s[i + 5] == ']')) {
            const int y = std::atoi(s.substr(i + 1, 4).c_str());
            if (isValidReleaseYear(y) && i > 0) {
                outYear = y;
                outHasExplicitMarker = true;
                cutPos = std::min(cutPos, i);
            }
        }
    }
    if (cutPos < s.size()) {
        s = s.substr(0, cutPos);
    }

    // Remove remaining bracketed tags "[1080p]", "(BluRay)", "{edition-Director's Cut}".
    std::string noBrackets;
    noBrackets.reserve(s.size());
    int bracketDepth = 0;
    for (char c : s) {
        if (c == '[' || c == '{') {
            bracketDepth++;
            outHasExplicitMarker = true;
            noBrackets.push_back(' ');
            continue;
        }
        if (c == ']' || c == '}') {
            if (bracketDepth > 0) bracketDepth--;
            noBrackets.push_back(' ');
            continue;
        }
        if (bracketDepth == 0) {
            noBrackets.push_back((c == '.' || c == '_') ? ' ' : c);
        }
    }

    // Tokenize by spaces and cut at first release stop-token or bare release year (after token 0).
    std::vector<std::string> tokens;
    std::istringstream iss(noBrackets);
    std::string tok;
    while (iss >> tok) {
        tokens.push_back(tok);
    }

    // Find the last bare 4-digit release year after token 0 (so "Blade Runner 2049 2017" or "1917 2019" works).
    size_t stopIdx = tokens.size();
    for (size_t i = 0; i < tokens.size(); i++) {
        const std::string low = toLowerAscii(tokens[i]);
        if (i > 0 && isReleaseStopToken(low)) {
            outHasExplicitMarker = true;
            stopIdx = std::min(stopIdx, i);
            break;
        }
        if (i > 0 && low.size() == 4 && isDigitsOnly(low)) {
            const int y = std::atoi(low.c_str());
            if (isValidReleaseYear(y)) {
                // Only cut if this is followed by a stop token or is the last numeric year.
                bool followedByAnotherYear = false;
                for (size_t j = i + 1; j < tokens.size(); j++) {
                    if (tokens[j].size() == 4 && isDigitsOnly(tokens[j]) &&
                        isValidReleaseYear(std::atoi(tokens[j].c_str()))) {
                        followedByAnotherYear = true;
                        break;
                    }
                }
                if (!followedByAnotherYear) {
                    if (!outYear.has_value()) outYear = y;
                    outHasExplicitMarker = true;
                    stopIdx = std::min(stopIdx, i);
                    break;
                }
            }
        }
    }

    std::string joined;
    for (size_t i = 0; i < stopIdx; i++) {
        std::string t = tokens[i];
        // Strip leading/trailing separator dashes/pipes/colons (e.g. "Cyberpunk - Edgerunners - S02E01")
        // while preserving internal hyphens inside compound words like "Spider-Man" or "X-Files".
        while (!t.empty() && (t.front() == '-' || t.front() == '|' || t.front() == ':')) {
            t.erase(t.begin());
        }
        while (!t.empty() && (t.back() == '-' || t.back() == '|' || t.back() == ':')) {
            t.pop_back();
        }
        if (t.empty() || t == "\xE2\x80\x93" || t == "\xE2\x80\x94") continue;
        if (!joined.empty()) joined.push_back(' ');
        joined += t;
    }
    return collapseSpaces(trimAscii(joined));
}

bool directoryHasSingleMainVideo(const std::filesystem::path& dirPath) {
    std::error_code ec;
    int checked = 0;
    int videoCount = 0;
    for (const auto& entry : std::filesystem::directory_iterator(
                 dirPath, std::filesystem::directory_options::skip_permission_denied, ec)) {
        if (ec || ++checked > 32) break;
        std::error_code itemEc;
        if (entry.is_regular_file(itemEc) && !itemEc && file_utils::isVideoPath(entry.path())) {
            videoCount++;
            if (videoCount > 2) return false;
        }
    }
    return videoCount >= 1 && videoCount <= 2;
}

platform::RgbaBitmap loadImageFileAsBitmap(const std::filesystem::path& filePath, const int maxDim) {
    LoadedImage img = decodeImageFile(filePath, /*decodeAnimation=*/false);
    return fitImageToMaxDim(img, maxDim);
}

std::filesystem::path findFirstExistingWithExts(
        const std::filesystem::path& dir, const std::vector<std::string>& stems) {
    static constexpr const char* kExts[] = {".jpg", ".jpeg", ".png", ".webp"};
    for (const std::string& stem : stems) {
        if (stem.empty()) continue;
        for (const char* ext : kExts) {
            const std::filesystem::path cand = dir / file_utils::pathFromUtf8(stem + ext);
            std::error_code ec;
            if (std::filesystem::is_regular_file(cand, ec) && !ec) {
                return cand;
            }
        }
    }
    return {};
}

// --- Local Index & Media Cache Disk Storage ---
int64_t nowEpochSeconds() {
    return static_cast<int64_t>(std::time(nullptr));
}

std::filesystem::path indexFilePathForKey(const std::string& cacheKey) {
    return mediaCacheRootDir() / "index" / file_utils::pathFromUtf8(hexHash64(cacheKey) + ".json");
}

std::filesystem::path assetDirFor(
        const std::string& provider, const std::string& mediaType, const std::string& mediaId) {
    return mediaCacheRootDir() / file_utils::pathFromUtf8(provider) / file_utils::pathFromUtf8(mediaType + "-" + mediaId);
}

std::string episodeStillFilename(const int season, const int episode) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "ep_s%02de%02d.png", std::clamp(season, 0, 99), std::clamp(episode, 0, 999));
    return std::string(buf);
}

CachedIndexEntry readIndexEntry(const std::string& cacheKey) {
    CachedIndexEntry out;
    std::string content;
    if (file_utils::readTextFile(indexFilePathForKey(cacheKey), content) != file_utils::ReadFileStatus::Ok) {
        return out;
    }
    JsonValue root;
    JsonParser parser(content);
    if (!parser.parse(root) || !root.isObject()) return out;

    out.found = true;
    out.isHit = (root.getString("status") == "ok");
    out.checkedAt = root.getInt64("checked_at", 0);
    out.provider = root.getString("provider");
    out.mediaType = root.getString("media_type");
    out.mediaId = root.getString("media_id");
    out.title = root.getString("title");
    return out;
}

void writeIndexEntry(const std::string& cacheKey, const CachedIndexEntry& entry) {
    std::ostringstream out;
    out << "{\n"
        << "  \"status\": \"" << (entry.isHit ? "ok" : "miss") << "\",\n"
        << "  \"checked_at\": " << entry.checkedAt << ",\n"
        << "  \"provider\": \"" << jsonEscape(entry.provider) << "\",\n"
        << "  \"media_type\": \"" << jsonEscape(entry.mediaType) << "\",\n"
        << "  \"media_id\": \"" << jsonEscape(entry.mediaId) << "\",\n"
        << "  \"title\": \"" << jsonEscape(entry.title) << "\"\n"
        << "}\n";
    file_utils::writeFileAtomic(indexFilePathForKey(cacheKey), out.str());
}

bool tryLoadCachedPng(const std::filesystem::path& pngPath, platform::RgbaBitmap& out, const int maxDim) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(pngPath, ec) || ec) return false;
    out = loadImageFileAsBitmap(pngPath, maxDim);
    return !out.rgba.empty() && out.width > 0 && out.height > 0;
}

bool tryLoadCachedAssetForEntry(
        const CachedIndexEntry& entry,
        const ParsedMediaQuery& query,
        const MediaArtMode mode,
        platform::RgbaBitmap& out,
        const int maxDim,
        const int targetW,
        const int targetH,
        const std::filesystem::path& sourceVideoPath,
        const std::function<bool()>& isCancelled) {
    if (!entry.found || !entry.isHit || entry.provider.empty() || entry.mediaId.empty()) return false;
    const std::filesystem::path dir = assetDirFor(entry.provider, entry.mediaType, entry.mediaId);
    const std::filesystem::path posterPath = dir / "poster.png";
    if (mode == MediaArtMode::MoviePoster) {
        return tryLoadCachedPng(posterPath, out, maxDim);
    }

    const int cardW = std::clamp(targetW, 32, maxDim);
    const int cardH = std::clamp(targetH, 32, maxDim);
    std::error_code ec;
    const bool hasPoster = std::filesystem::is_regular_file(posterPath, ec) && !ec;
    ec.clear();
    const bool noPoster = std::filesystem::is_regular_file(dir / "no_poster.flag", ec) && !ec;

    auto loadSceneWithOptionalCornerPoster = [&](const std::filesystem::path& scenePath) -> bool {
        platform::RgbaBitmap sceneBmp;
        if (!tryLoadCachedPng(scenePath, sceneBmp, maxDim)) return false;
        if (hasPoster) {
            platform::RgbaBitmap posterBmp;
            if (tryLoadCachedPng(posterPath, posterBmp, maxDim)) {
                std::vector<uint8_t> comp = composeSceneWithCornerPoster(
                        sceneBmp.rgba.data(), sceneBmp.width, sceneBmp.height,
                        posterBmp.rgba.data(), posterBmp.width, posterBmp.height,
                        cardW, cardH);
                if (!comp.empty()) {
                    out.rgba = std::move(comp);
                    out.width = cardW;
                    out.height = cardH;
                    out.isThumbnail = true;
                    return true;
                }
            }
        }
        if (!noPoster && !hasPoster) {
            // Scene still is cached, but show/movie poster hasn't been fetched yet;
            // let the background worker grab poster.png once so the corner poster overlay can be applied.
            return false;
        }
        std::vector<uint8_t> fitted = coverCropResizeRgba(
                sceneBmp.rgba.data(), sceneBmp.width, sceneBmp.height, cardW, cardH);
        if (fitted.empty()) return false;
        out.rgba = std::move(fitted);
        out.width = cardW;
        out.height = cardH;
        out.isThumbnail = true;
        return true;
    };

    if (query.kind == MediaQueryKind::TvEpisode && query.season.has_value() && query.episode.has_value()) {
        const std::filesystem::path epPath = dir / file_utils::pathFromUtf8(episodeStillFilename(*query.season, *query.episode));
        std::error_code epEc;
        if (std::filesystem::is_regular_file(epPath, epEc) && !epEc) {
            return loadSceneWithOptionalCornerPoster(epPath);
        }
    }

    const std::filesystem::path scenePath = dir / "scene_16x9.png";
    ec.clear();
    if (std::filesystem::is_regular_file(scenePath, ec) && !ec) {
        if (loadSceneWithOptionalCornerPoster(scenePath)) {
            return true;
        }
    }

    // For poster-only movies (e.g. Wikipedia/iTunes or TMDB without backdrop), extract and cache a
    // clean scene frame directly from the movie video file and overlay the mini-poster in the top-left.
    if (query.kind == MediaQueryKind::Movie && !sourceVideoPath.empty() && hasPoster) {
        const std::filesystem::path videoScenePath = dir / "video_scene.png";
        ec.clear();
        if (std::filesystem::is_regular_file(videoScenePath, ec) && !ec) {
            if (loadSceneWithOptionalCornerPoster(videoScenePath)) {
                return true;
            }
        }
        ec.clear();
        const bool isPosterOnly =
                entry.provider == "wiki" ||
                entry.provider == "itunes" ||
                (std::filesystem::is_regular_file(dir / "poster_only.flag", ec) && !ec);
        if (isPosterOnly) {
            platform::RgbaBitmap sceneBmp = media::extractBestVideoSceneRgba(
                    sourceVideoPath, maxDim, /*timeoutMs=*/5500, isCancelled);
            if (isCancelled && isCancelled()) return false;
            if (!sceneBmp.rgba.empty() && sceneBmp.width > 0 && sceneBmp.height > 0) {
                writePngFileAtomic(videoScenePath, sceneBmp.rgba.data(), sceneBmp.width, sceneBmp.height);
                platform::RgbaBitmap posterBmp;
                if (tryLoadCachedPng(posterPath, posterBmp, maxDim)) {
                    std::vector<uint8_t> comp = composeSceneWithCornerPoster(
                            sceneBmp.rgba.data(), sceneBmp.width, sceneBmp.height,
                            posterBmp.rgba.data(), posterBmp.width, posterBmp.height,
                            cardW, cardH);
                    if (!comp.empty()) {
                        out.rgba = std::move(comp);
                        out.width = cardW;
                        out.height = cardH;
                        out.isThumbnail = true;
                        return true;
                    }
                }
            }
        }
    }

    platform::RgbaBitmap cardBmp;
    if (tryLoadCachedPng(dir / "card_16x9.png", cardBmp, maxDim)) {
        if (cardBmp.width != cardW || cardBmp.height != cardH) {
            std::vector<uint8_t> fitted = coverCropResizeRgba(
                    cardBmp.rgba.data(), cardBmp.width, cardBmp.height, cardW, cardH);
            if (!fitted.empty()) {
                cardBmp.rgba = std::move(fitted);
                cardBmp.width = cardW;
                cardBmp.height = cardH;
            }
        }
        out = std::move(cardBmp);
        return true;
    }
    return false;
}

}  // namespace detail

using namespace detail;

std::filesystem::path mediaCacheRootDir() {
    return platform::epsydoHomeDir() / "media";
}

std::string formatDisplayTitle(const std::string& rawTitle) {
    const std::string trimmed = trimAscii(rawTitle);
    if (trimmed.empty()) return {};

    // Determine whether the entire input is uniform case (all lower or all upper ASCII letters).
    bool hasLower = false;
    bool hasUpper = false;
    for (const unsigned char ch : trimmed) {
        if (ch >= 'a' && ch <= 'z') hasLower = true;
        else if (ch >= 'A' && ch <= 'Z') hasUpper = true;
    }
    const bool hasMixedCase = hasLower && hasUpper;

    auto isMinorWord = [](const std::string& w) {
        static const char* const kMinor[] = {
            "a", "an", "and", "as", "at", "but", "by", "for", "from",
            "in", "into", "nor", "of", "off", "on", "onto", "or", "out",
            "over", "per", "the", "to", "up", "via", "vs", "with",
        };
        for (const char* m : kMinor) {
            if (w == m) return true;
        }
        return false;
    };

    auto isKnownAcronym = [](const std::string& w) {
        static const char* const kAcronyms[] = {
            "csi", "fbi", "ncis", "cia", "nsa", "nypd", "lapd", "swat",
            "usa", "uk", "nyc", "ufc", "wwe", "nfl", "nba", "mlb", "nhl",
            "snl", "bbc", "hbo", "mtv", "tv", "dc", "fx",
            "ii", "iii", "iv", "vi", "vii", "viii", "ix", "xi", "xii",
        };
        for (const char* a : kAcronyms) {
            if (w == a) return true;
        }
        return false;
    };

    // Split on ASCII whitespace into tokens.
    std::vector<std::string> tokens;
    size_t pos = 0;
    while (pos < trimmed.size()) {
        while (pos < trimmed.size() && std::isspace(static_cast<unsigned char>(trimmed[pos]))) pos++;
        if (pos >= trimmed.size()) break;
        const size_t start = pos;
        while (pos < trimmed.size() && !std::isspace(static_cast<unsigned char>(trimmed[pos]))) pos++;
        tokens.push_back(trimmed.substr(start, pos - start));
    }
    if (tokens.empty()) return {};

    auto formatSegment = [&](const std::string& seg, const bool forceCap) -> std::string {
        if (seg.empty()) return seg;

        // Analyze ASCII letters inside this segment.
        size_t firstLetter = std::string::npos;
        size_t letterCount = 0;
        bool segAllUpper = true;
        bool hasInternalUpper = false;
        std::string alphaCore;
        for (size_t i = 0; i < seg.size(); i++) {
            const unsigned char ch = static_cast<unsigned char>(seg[i]);
            if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) {
                if (firstLetter == std::string::npos) firstLetter = i;
                else if (ch >= 'A' && ch <= 'Z') hasInternalUpper = true;
                if (ch >= 'a' && ch <= 'z') segAllUpper = false;
                letterCount++;
                alphaCore.push_back(static_cast<char>(std::tolower(ch)));
            }
        }
        if (letterCount == 0) return seg;

        // Preserve deliberate mixed-case names (e.g. "VisionQuest", "iCarly", "S.H.I.E.L.D.")
        // or short all-caps acronyms (e.g. "LA", "NYC", "CSI") when the overall string is mixed-case.
        if (hasMixedCase) {
            if (hasInternalUpper && !segAllUpper) return seg;
            if (segAllUpper && letterCount >= 2 && letterCount <= 4) return seg;
        }

        if (isKnownAcronym(alphaCore)) {
            std::string out = seg;
            for (char& c : out) {
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            }
            return out;
        }

        if (!forceCap && isMinorWord(alphaCore)) {
            std::string out = seg;
            for (char& c : out) {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            }
            return out;
        }

        // Standard Title Case: capitalize the first ASCII letter, lowercase remaining ASCII letters
        // (keeps apostrophe contractions/possessives like "Don't" and "Marvel's" natural).
        std::string out = seg;
        for (size_t i = 0; i < out.size(); i++) {
            char& c = out[i];
            if (i == firstLetter) {
                if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
            } else if (c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c - 'A' + 'a');
            }
        }
        return out;
    };

    std::string result;
    result.reserve(trimmed.size());
    bool afterSubtitlePunct = false;

    for (size_t ti = 0; ti < tokens.size(); ti++) {
        if (ti > 0) result.push_back(' ');
        const std::string& tok = tokens[ti];
        const bool isFirstOrLast = (ti == 0 || ti + 1 == tokens.size());

        // Split hyphenated compounds (e.g. "spider-man" -> "Spider-Man", "x-files" -> "X-Files").
        if (tok.find('-') != std::string::npos && tok.size() > 1) {
            size_t segStart = 0;
            bool firstSeg = true;
            while (segStart <= tok.size()) {
                const size_t dash = tok.find('-', segStart);
                const std::string seg = (dash == std::string::npos)
                        ? tok.substr(segStart)
                        : tok.substr(segStart, dash - segStart);
                if (!firstSeg) result.push_back('-');
                result += formatSegment(seg, true);
                firstSeg = false;
                if (dash == std::string::npos) break;
                segStart = dash + 1;
            }
        } else {
            result += formatSegment(tok, isFirstOrLast || afterSubtitlePunct);
        }

        const char back = tok.back();
        afterSubtitlePunct = (back == ':' || back == '-' || back == '/' || back == '!' || back == '?');
    }

    return result;
}

std::string cleanServiceTitleForDisplay(const std::string& rawTitle) {
    std::string out = trimAscii(rawTitle);
    // Strip trailing disambiguation parens from Wikipedia / iTunes (e.g. " (2026 film)",
    // " (film)", " (2025 documentary)", " (TV series)", " (miniseries)", " (1999)").
    while (out.size() > 4 && out.back() == ')') {
        const size_t open = out.rfind(" (");
        if (open == std::string::npos || open == 0) break;
        const std::string inside = toLowerAscii(trimAscii(out.substr(open + 2, out.size() - open - 3)));
        const bool isYearOnly = (inside.size() == 4 && isDigitsOnly(inside) && isValidReleaseYear(std::atoi(inside.c_str())));
        const bool isMediaDisambig =
                inside == "film" ||
                inside == "movie" ||
                inside == "documentary" ||
                inside == "tv series" ||
                inside == "television series" ||
                inside == "miniseries" ||
                inside == "tv miniseries" ||
                inside == "animated series" ||
                (inside.size() >= 6 && isDigitsOnly(inside.substr(0, 4)) && inside[4] == ' ' &&
                 (inside.find("film", 5) != std::string::npos ||
                  inside.find("movie", 5) != std::string::npos ||
                  inside.find("documentary", 5) != std::string::npos ||
                  inside.find("series", 5) != std::string::npos));
        if (!isYearOnly && !isMediaDisambig) break;
        out = trimAscii(out.substr(0, open));
    }
    return out;
}

std::optional<std::string> tryReadCachedMediaTitle(const std::string& cacheKey) {
    if (cacheKey.empty()) return std::nullopt;
    const CachedIndexEntry entry = readIndexEntry(cacheKey);
    if (entry.found && entry.isHit && !entry.title.empty()) {
        const std::string cleaned = cleanServiceTitleForDisplay(entry.title);
        if (!cleaned.empty()) return cleaned;
    }
    return std::nullopt;
}

std::optional<MediaOverlayInfo> resolveMediaOverlayInfo(
        const std::filesystem::path& path,
        const bool isDirectory,
        const bool checkDiskCache) {
    if (isDirectory) return std::nullopt;
    const ParsedMediaQuery query = parseMediaTitle(path, false);
    if (!query.valid()) return std::nullopt;
    if (query.kind != MediaQueryKind::TvEpisode && query.kind != MediaQueryKind::Movie) {
        return std::nullopt;
    }

    std::optional<std::string> officialTitle;
    if (checkDiskCache) {
        officialTitle = tryReadCachedMediaTitle(query.cacheKey);
    }

    // For movies, require either an explicit release year in the filename or a confirmed cached
    // movie match so random personal/AI clips (e.g. "my_render.mp4") never get fake movie overlays.
    if (query.kind == MediaQueryKind::Movie && !query.year.has_value() && !officialTitle.has_value()) {
        return std::nullopt;
    }

    MediaOverlayInfo info;
    info.kind = query.kind;
    info.cacheKey = query.cacheKey;
    info.year = query.year;
    info.season = query.season;
    info.episode = query.episode;
    info.title = officialTitle.has_value() ? *officialTitle : formatDisplayTitle(query.title);
    if (info.title.empty()) return std::nullopt;
    return info;
}

ParsedMediaQuery interrogateVideoMedia(
        const std::filesystem::path& path,
        const bool isDirectory,
        const float videoAspectRatio) {
    ParsedMediaQuery out;
    if (path.empty() || isDirectory) return out;

    // Only video files (with a video extension) get media-art lookup; folders always keep
    // the normal folder thumbnail look.
    if (!file_utils::isVideoPath(path)) return out;

    // Portrait or square videos (phone clips, vertical shorts, square renders) are never movies/TV.
    if (videoAspectRatio > 0.0f && videoAspectRatio < 1.25f) return out;

    const std::string rawName = file_utils::utf8FromPath(path.stem());
    if (rawName.empty()) return out;

    const std::string lowerRaw = toLowerAscii(trimAscii(rawName));

    // 1. Check for explicit TV episode tag (S01E02 / 1x02) in filename.
    const TvEpisodeMatch epMatch = findTvEpisodeTag(rawName);
    if (epMatch.found) {
        std::optional<int> year;
        bool dummyMarker = false;
        std::string showTitle;
        if (epMatch.matchStart > 0) {
            showTitle = cleanMediaTitleString(rawName.substr(0, epMatch.matchStart), year, dummyMarker);
        }
        // If filename started with S01E02 (no show name in stem), pull show name from parent / grandparent folder.
        if (showTitle.size() < 2) {
            std::filesystem::path p = path.parent_path();
            if (parseSeasonFolderNumber(file_utils::utf8FromPath(p.filename())).has_value()) {
                p = p.parent_path();
            }
            const std::string pName = file_utils::utf8FromPath(p.filename());
            if (!pName.empty() && !isIgnoredFolderName(toLowerAscii(trimAscii(pName)))) {
                showTitle = cleanMediaTitleString(pName, year, dummyMarker);
            }
        }
        if (showTitle.size() >= 2 && !isNonMovieStem(toLowerAscii(showTitle))) {
            out.kind = MediaQueryKind::TvEpisode;
            out.title = showTitle;
            out.year = year;
            out.season = epMatch.season;
            out.episode = epMatch.episode;
            out.cacheKey = "tv|" + toLowerAscii(showTitle);
            return out;
        }
    }

    // 2. Check if video sits inside a "Show/Season XX/" directory with episode number prefix (e.g. "02 - Title.mkv").
    const std::filesystem::path parentDir = path.parent_path();
    if (const auto seasonNum = parseSeasonFolderNumber(file_utils::utf8FromPath(parentDir.filename()));
        seasonNum.has_value()) {
        const std::filesystem::path showDir = parentDir.parent_path();
        const std::string showDirName = file_utils::utf8FromPath(showDir.filename());
        if (!showDirName.empty() && !isIgnoredFolderName(toLowerAscii(trimAscii(showDirName)))) {
            std::optional<int> year;
            bool dummyMarker = false;
            const std::string showTitle = cleanMediaTitleString(showDirName, year, dummyMarker);
            if (showTitle.size() >= 2 && !isNonMovieStem(toLowerAscii(showTitle))) {
                out.kind = MediaQueryKind::TvEpisode;
                out.title = showTitle;
                out.year = year;
                out.season = seasonNum;
                // Extract leading episode number if present ("02 - Name" or "Episode 02").
                std::string s = lowerRaw;
                if (s.rfind("episode", 0) == 0) s = trimAscii(s.substr(7));
                else if (s.rfind("ep", 0) == 0) s = trimAscii(s.substr(2));
                size_t dEnd = 0;
                while (dEnd < s.size() && std::isdigit(static_cast<unsigned char>(s[dEnd])) && dEnd < 3) dEnd++;
                if (dEnd > 0) {
                    const int ep = std::atoi(s.substr(0, dEnd).c_str());
                    if (ep >= 1 && ep <= 999) out.episode = ep;
                }
                out.cacheKey = "tv|" + toLowerAscii(showTitle);
                return out;
            }
        }
    }

    // 3. Movie interrogation: strictly requires BOTH a valid title AND an explicit release year
    // (never guessed from resolution tags like 1080p, codecs, or file size).
    if (isNonMovieStem(lowerRaw)) {
        // Still allow generic filename (e.g. "movie.mkv") inside a clearly named single-video
        // movie folder like "Inception (2010)/movie.mkv", but reject camera/date-stamped clips.
        static const std::unordered_set<std::string> kFolderFallbackStems = {
            "movie", "video", "film", "feature", "main", "disc1", "disc2", "cd1", "cd2",
        };
        if (kFolderFallbackStems.find(lowerRaw) == kFolderFallbackStems.end()) {
            return out;
        }
    }

    std::optional<int> year;
    bool dummyMarker = false;
    std::string title = cleanMediaTitleString(rawName, year, dummyMarker);
    const bool filenameHasValidMovie =
            year.has_value() && title.size() >= 2 && !isNonMovieStem(toLowerAscii(title));

    if (!filenameHasValidMovie) {
        // Parent folder fallback ONLY for a single-main-video folder whose own name has Title + Year.
        const std::string parentName = file_utils::utf8FromPath(parentDir.filename());
        if (!parentName.empty() && !isIgnoredFolderName(toLowerAscii(trimAscii(parentName))) &&
            !isNonMovieStem(toLowerAscii(trimAscii(parentName))) &&
            directoryHasSingleMainVideo(parentDir)) {
            std::optional<int> pYear;
            bool pMarker = false;
            const std::string pTitle = cleanMediaTitleString(parentName, pYear, pMarker);
            if (pYear.has_value() && pTitle.size() >= 2 && !isNonMovieStem(toLowerAscii(pTitle))) {
                title = pTitle;
                year = pYear;
            } else {
                return out;
            }
        } else {
            return out;
        }
    }

    out.kind = MediaQueryKind::Movie;
    out.title = title;
    out.year = year;
    out.cacheKey = "movie|" + toLowerAscii(title) + "|" + std::to_string(*year);
    return out;
}

ParsedMediaQuery parseMediaTitle(const std::filesystem::path& path, const bool isDirectory) {
    return interrogateVideoMedia(path, isDirectory, 0.0f);
}

float probeVideoDisplayAspectCached(
        const std::filesystem::path& path,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    static std::mutex sCacheMu;
    static std::unordered_map<std::string, std::pair<file_utils::FileStamp, float>> sAspectCache;

    const file_utils::FileStamp stamp = file_utils::readFileStamp(path);
    const bool cacheable = stamp.valid && stamp.size >= 1024u;
    const std::string key = cacheable ? file_utils::utf8FromPath(path) : std::string{};
    if (!key.empty()) {
        const std::lock_guard<std::mutex> lk(sCacheMu);
        if (const auto it = sAspectCache.find(key); it != sAspectCache.end() && it->second.first == stamp) {
            return it->second.second;
        }
    }

    const float ar = media::probeVideoDisplayAspect(path, timeoutMs, isCancelled);
    if (!key.empty() && ar > 0.0f && !(isCancelled && isCancelled())) {
        const std::lock_guard<std::mutex> lk(sCacheMu);
        if (sAspectCache.size() >= 4096u) sAspectCache.clear();
        sAspectCache[key] = {stamp, ar};
    }
    return ar;
}

platform::RgbaBitmap tryLoadLocalSidecarOrEmbeddedArt(
        const std::filesystem::path& path,
        const bool isDirectory,
        const MediaArtMode mode,
        const int maxDim,
        const bool checkEmbeddedCoverArt,
        const std::function<float()>& getVideoAr,
        const std::function<bool()>& isCancelled,
        bool* outIsMoviePoster = nullptr) {
    if (outIsMoviePoster != nullptr) *outIsMoviePoster = false;
    platform::RgbaBitmap out;
    if (path.empty() || maxDim <= 0) return out;
    if (isCancelled && isCancelled()) return out;

    const bool isVideo = !isDirectory && file_utils::isVideoPath(path);
    if (!isDirectory && !isVideo) return out;

    auto resolveCardDims = [&](int& cardW, int& cardH, bool& videoIsNonWide) {
        const float videoAr = isVideo && getVideoAr ? getVideoAr() : 0.0f;
        cardW = kCardW;
        cardH = kCardH;
        if (isVideo && videoAr > 0.2f) {
            computeDimsForAspect(videoAr, maxDim, cardW, cardH);
        }
        videoIsNonWide = isVideo && videoAr > 0.0f && videoAr < 1.25f;
    };

    // 1. Check explicit local sidecar artwork next to the video or inside the folder (instant, zero network).
    // Never match bare "<stem>.png/.jpg" next to "<stem>.mp4" because generated/companion images
    // routinely share a filename stem with non-movie videos.
    std::filesystem::path sidecarLand;
    std::filesystem::path sidecarPoster;
    if (isDirectory) {
        sidecarLand = findFirstExistingWithExts(path, {"landscape", "fanart", "backdrop", "thumb", "banner"});
        sidecarPoster = findFirstExistingWithExts(path, {"poster", "folder", "cover"});
    } else {
        const std::filesystem::path parent = path.parent_path();
        const std::string stem = file_utils::utf8FromPath(path.stem());
        sidecarLand = findFirstExistingWithExts(parent, {
            stem + "-landscape", stem + "-fanart", stem + "-backdrop", stem + "-thumb",
        });
        sidecarPoster = findFirstExistingWithExts(parent, {
            stem + "-poster", stem + "-cover",
        });
        if ((sidecarLand.empty() || sidecarPoster.empty()) && directoryHasSingleMainVideo(parent)) {
            std::filesystem::path dirLand = sidecarLand.empty()
                    ? findFirstExistingWithExts(parent, {"landscape", "fanart", "backdrop", "thumb"})
                    : std::filesystem::path{};
            std::filesystem::path dirPoster = sidecarPoster.empty()
                    ? findFirstExistingWithExts(parent, {"poster", "folder", "cover"})
                    : std::filesystem::path{};
            if (!dirLand.empty() || !dirPoster.empty()) {
                int dummyW = 0, dummyH = 0;
                bool nonWide = false;
                resolveCardDims(dummyW, dummyH, nonWide);
                if (!nonWide) {
                    if (sidecarLand.empty()) sidecarLand = std::move(dirLand);
                    if (sidecarPoster.empty()) sidecarPoster = std::move(dirPoster);
                }
            }
        }
    }

    if (isCancelled && isCancelled()) return {};

    if (!sidecarLand.empty() || !sidecarPoster.empty()) {
        int cardW = kCardW;
        int cardH = kCardH;
        bool videoIsNonWide = false;
        resolveCardDims(cardW, cardH, videoIsNonWide);
        if (isCancelled && isCancelled()) return {};

        if (mode == MediaArtMode::MoviePoster) {
            if (!sidecarPoster.empty()) {
                out = loadImageFileAsBitmap(sidecarPoster, maxDim);
                if (!out.rgba.empty()) {
                    if (outIsMoviePoster != nullptr) *outIsMoviePoster = true;
                    return out;
                }
            }
        } else {
            if (!sidecarLand.empty()) {
                LoadedImage img = decodeImageFile(sidecarLand, false);
                if (img.pixels != nullptr && img.width > 0 && img.height > 0) {
                    std::vector<uint8_t> card;
                    if (!sidecarPoster.empty() && !videoIsNonWide) {
                        LoadedImage pImg = decodeImageFile(sidecarPoster, false);
                        if (pImg.pixels != nullptr && pImg.width > 0 && pImg.height > 0) {
                            card = composeSceneWithCornerPoster(
                                    img.pixels, img.width, img.height,
                                    pImg.pixels, pImg.width, pImg.height,
                                    cardW, cardH);
                        }
                    }
                    if (card.empty()) {
                        card = coverCropResizeRgba(img.pixels, img.width, img.height, cardW, cardH);
                    }
                    if (!card.empty()) {
                        out.rgba = std::move(card);
                        out.width = cardW;
                        out.height = cardH;
                        out.isThumbnail = true;
                        return out;
                    }
                }
            }
            if (!sidecarPoster.empty()) {
                LoadedImage img = decodeImageFile(sidecarPoster, false);
                if (img.pixels != nullptr && img.width > 0 && img.height > 0) {
                    std::vector<uint8_t> card = videoIsNonWide
                            ? coverCropResizeRgba(img.pixels, img.width, img.height, cardW, cardH)
                            : composeLandscapeCardFromPoster(
                                    nullptr, 0, 0, img.pixels, img.width, img.height, cardW, cardH);
                    if (!card.empty()) {
                        out.rgba = std::move(card);
                        out.width = cardW;
                        out.height = cardH;
                        out.isThumbnail = true;
                        return out;
                    }
                }
            }
        }
    }

    // 2. Check container-embedded cover art inside MP4/M4V/MKV video files (zero network).
    if (isVideo && checkEmbeddedCoverArt) {
        const media::EmbeddedArtPreference pref = (mode == MediaArtMode::MoviePoster)
                ? media::EmbeddedArtPreference::Poster
                : media::EmbeddedArtPreference::Landscape;
        platform::RgbaBitmap embedded = media::extractVideoCoverArtRgba(
                path, maxDim, pref, /*timeoutMs=*/1500, isCancelled);
        if (isCancelled && isCancelled()) return {};
        if (!embedded.rgba.empty() && embedded.width > 0 && embedded.height > 0) {
            int cardW = kCardW;
            int cardH = kCardH;
            bool videoIsNonWide = false;
            resolveCardDims(cardW, cardH, videoIsNonWide);
            if (isCancelled && isCancelled()) return {};

            const float artAr = static_cast<float>(embedded.width) / static_cast<float>(embedded.height);
            if (mode == MediaArtMode::MoviePoster) {
                // Only treat embedded cover art as a movie poster override when it's a vertical poster
                // embedded inside a widescreen video (not a generated video's own matching-aspect frame).
                if (outIsMoviePoster != nullptr) {
                    *outIsMoviePoster = (!videoIsNonWide && artAr < 0.90f);
                }
                return embedded;
            }
            if (videoIsNonWide || artAr >= 1.30f) {
                // Keep the exact aspect ratio of the video (never widen portrait/square videos).
                std::vector<uint8_t> card = coverCropResizeRgba(
                        embedded.rgba.data(), embedded.width, embedded.height, cardW, cardH);
                if (!card.empty()) {
                    out.rgba = std::move(card);
                    out.width = cardW;
                    out.height = cardH;
                    out.isThumbnail = true;
                    return out;
                }
            } else {
                std::vector<uint8_t> card = composeLandscapeCardFromPoster(
                        nullptr, 0, 0, embedded.rgba.data(), embedded.width, embedded.height, cardW, cardH);
                if (!card.empty()) {
                    out.rgba = std::move(card);
                    out.width = cardW;
                    out.height = cardH;
                    out.isThumbnail = true;
                    return out;
                }
            }
        }
    }
    return {};
}

platform::RgbaBitmap tryLoadLocalOrCachedMediaArt(
        const std::filesystem::path& path,
        const bool isDirectory,
        const MediaArtMode mode,
        const int maxDim,
        const bool checkEmbeddedCoverArt,
        const std::function<bool()>& isCancelled,
        bool* outIsMoviePoster,
        const bool allowOnlineCache) {
    if (outIsMoviePoster != nullptr) *outIsMoviePoster = false;
    if (isDirectory || !file_utils::isVideoPath(path)) return {};

    // Probe video aspect lazily (and cached in-memory) so videos with no sidecar/embedded/cached
    // media art never pay an FFmpeg file open on the fast thumbnail lane.
    bool probedAr = false;
    float cachedAr = 0.0f;
    const auto getVideoAr = [&]() -> float {
        if (!probedAr) {
            probedAr = true;
            cachedAr = probeVideoDisplayAspectCached(path, /*timeoutMs=*/1000, isCancelled);
        }
        return cachedAr;
    };

    platform::RgbaBitmap out = tryLoadLocalSidecarOrEmbeddedArt(
            path, isDirectory, mode, maxDim, checkEmbeddedCoverArt, getVideoAr, isCancelled, outIsMoviePoster);
    if (!out.rgba.empty() || (isCancelled && isCancelled()) || !allowOnlineCache) return out;

    // 3. Check already-downloaded disk cache under ~/.epsydo/media/ (zero network).
    const ParsedMediaQuery query = interrogateVideoMedia(path, isDirectory);
    if (query.valid()) {
        const CachedIndexEntry entry = readIndexEntry(query.cacheKey);
        if (entry.found && entry.isHit) {
            const float videoAr = getVideoAr();
            if (isCancelled && isCancelled()) return {};
            // Never apply online movie/TV artwork to non-wide (portrait/square) clips such as phone/AI videos.
            if (videoAr > 0.0f && videoAr < 1.25f) {
                return {};
            }
            int cardW = kCardW;
            int cardH = kCardH;
            if (videoAr > 0.2f) {
                computeDimsForAspect(videoAr, maxDim, cardW, cardH);
            }
            if (tryLoadCachedAssetForEntry(entry, query, mode, out, maxDim, cardW, cardH, path, isCancelled)) {
                if (mode == MediaArtMode::MoviePoster) {
                    if (outIsMoviePoster != nullptr) *outIsMoviePoster = true;
                }
                return out;
            }
        }
    }

    return {};
}

platform::RgbaBitmap tryLoadCachedMediaArtForFolderPreview(
        const std::filesystem::path& path,
        const MediaArtMode mode,
        const int maxDim) {
    platform::RgbaBitmap out;
    if (path.empty() || !file_utils::isVideoPath(path)) return out;
    const ParsedMediaQuery query = parseMediaTitle(path, false);
    if (!query.valid()) return out;

    const CachedIndexEntry entry = readIndexEntry(query.cacheKey);
    if (!entry.found || !entry.isHit || entry.provider.empty() || entry.mediaId.empty()) {
        return out;
    }

    const std::filesystem::path dir = assetDirFor(entry.provider, entry.mediaType, entry.mediaId);
    auto tryPng = [&](const std::filesystem::path& p) -> bool {
        if (!tryLoadCachedPng(p, out, maxDim)) return false;
        out.isThumbnail = true;
        return true;
    };

    if (mode == MediaArtMode::MoviePoster) {
        if (tryPng(dir / "poster.png")) return out;
    }
    if (query.kind == MediaQueryKind::TvEpisode && query.season.has_value() && query.episode.has_value()) {
        if (tryPng(dir / file_utils::pathFromUtf8(episodeStillFilename(*query.season, *query.episode)))) {
            return out;
        }
    }
    if (tryPng(dir / "scene_16x9.png")) return out;
    if (tryPng(dir / "video_scene.png")) return out;
    if (tryPng(dir / "card_16x9.png")) return out;
    if (tryPng(dir / "poster.png")) return out;
    return {};
}

// --- MediaArtService Implementation ---
MediaArtService::~MediaArtService() {
    stop();
}

void MediaArtService::start() {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (running_) return;
    running_ = true;
    stopping_ = false;
    stoppingAtomic_.store(false, std::memory_order_release);
    workers_.reserve(2);
    for (int i = 0; i < 2; i++) {
        workers_.emplace_back([this]() { workerLoop(); });
    }
}

void MediaArtService::requestStop() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) return;
        stopping_ = true;
        stoppingAtomic_.store(true, std::memory_order_release);
        pending_.clear();
        completed_.clear();
        for (auto& [wid, tok] : windowTokens_) {
            tok++;
        }
    }
    cv_.notify_all();
    queryCv_.notify_all();
}

void MediaArtService::stop() {
    requestStop();
    for (std::thread& t : workers_) {
        if (t.joinable()) t.join();
    }
    workers_.clear();
    const std::lock_guard<std::mutex> lock(mutex_);
    pending_.clear();
    completed_.clear();
    inFlightCount_ = 0;
    running_ = false;
    stopping_ = false;
    stoppingAtomic_.store(false, std::memory_order_release);
}

void MediaArtService::setTmdbApiKey(std::string key) {
    const std::lock_guard<std::mutex> lock(mutex_);
    tmdbApiKey_ = std::move(key);
}

std::string MediaArtService::tmdbApiKey() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return tmdbApiKey_;
}

bool MediaArtService::hasTmdbApiKey() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !tmdbApiKey_.empty();
}

void MediaArtService::enqueueFolderItems(
        const uint64_t windowId,
        const uint64_t folderGeneration,
        const MediaArtMode mode,
        const uint8_t bgR,
        const uint8_t bgG,
        const uint8_t bgB,
        std::vector<MediaArtJobItem> items) {
    if (items.empty()) {
        cancelWindow(windowId);
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (!running_ || stopping_) return;
        const uint64_t tok = ++windowTokens_[windowId];
        windowActiveGen_[windowId] = folderGeneration;

        // Drop stale pending/completed items for this window only.
        pending_.erase(
                std::remove_if(pending_.begin(), pending_.end(),
                        [windowId](const QueuedJob& q) { return q.windowId == windowId; }),
                pending_.end());
        completed_.erase(
                std::remove_if(completed_.begin(), completed_.end(),
                        [windowId](const CompletedMediaArt& c) { return c.windowId == windowId; }),
                completed_.end());

        for (MediaArtJobItem& it : items) {
            QueuedJob job;
            job.windowId = windowId;
            job.folderGeneration = folderGeneration;
            job.windowToken = tok;
            job.mode = mode;
            job.bgR = bgR;
            job.bgG = bgG;
            job.bgB = bgB;
            job.fileIndex = it.fileIndex;
            job.path = std::move(it.path);
            job.isDirectory = it.isDirectory;
            pending_.push_back(std::move(job));
        }
    }
    cv_.notify_all();
}

void MediaArtService::cancelWindow(const uint64_t windowId) {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        ++windowTokens_[windowId];
        pending_.erase(
                std::remove_if(pending_.begin(), pending_.end(),
                        [windowId](const QueuedJob& q) { return q.windowId == windowId; }),
                pending_.end());
        completed_.erase(
                std::remove_if(completed_.begin(), completed_.end(),
                        [windowId](const CompletedMediaArt& c) { return c.windowId == windowId; }),
                completed_.end());
    }
    cv_.notify_all();
}

size_t MediaArtService::pollCompleted(
        const uint64_t windowId,
        const uint64_t folderGeneration,
        const MediaArtMode mode,
        std::vector<CompletedThumb>& out,
        const size_t maxCount) {
    const std::lock_guard<std::mutex> lock(mutex_);
    size_t drained = 0;
    for (auto it = completed_.begin(); it != completed_.end() && drained < maxCount; ) {
        if (it->windowId == windowId) {
            if (it->thumb.folderGeneration == folderGeneration && it->mode == mode) {
                out.push_back(std::move(it->thumb));
                drained++;
            }
            it = completed_.erase(it);
        } else {
            ++it;
        }
    }
    return drained;
}

bool MediaArtService::hasPendingOrCompletedWork() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return !pending_.empty() || inFlightCount_ > 0 || !completed_.empty();
}

bool MediaArtService::isJobCancelled(
        const uint64_t windowId, const uint64_t folderGeneration, const uint64_t windowToken) const {
    if (stoppingAtomic_.load(std::memory_order_acquire)) return true;
    const std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_) return true;
    const auto tokIt = windowTokens_.find(windowId);
    if (tokIt == windowTokens_.end() || tokIt->second != windowToken) return true;
    const auto genIt = windowActiveGen_.find(windowId);
    return genIt == windowActiveGen_.end() || genIt->second != folderGeneration;
}

platform::RgbaBitmap MediaArtService::fetchOrLoadOnlineArt(
        const ParsedMediaQuery& query,
        const MediaArtMode mode,
        const std::string& tmdbKey,
        const int targetW,
        const int targetH,
        const std::function<bool()>& isCancelled,
        std::string* outOfficialTitle,
        const std::filesystem::path& sourceVideoPath) {
    platform::RgbaBitmap result;
    if (outOfficialTitle != nullptr) outOfficialTitle->clear();
    if (!query.valid() || (isCancelled && isCancelled())) return result;

    // Deduplicate concurrent lookups for the exact same show/movie across threads.
    const std::string dedupKey = query.cacheKey + "|" +
            (mode == MediaArtMode::MoviePoster ? "p" : "l") +
            ((mode == MediaArtMode::LandscapeCard && query.season.has_value() && query.episode.has_value())
                    ? ("|" + std::to_string(*query.season) + "x" + std::to_string(*query.episode))
                    : "");

    {
        std::unique_lock<std::mutex> qlk(queryMutex_);
        queryCv_.wait(qlk, [&]() {
            return stoppingAtomic_.load(std::memory_order_acquire) ||
                   (isCancelled && isCancelled()) ||
                   inFlightQueries_.find(dedupKey) == inFlightQueries_.end();
        });
        if (stoppingAtomic_.load(std::memory_order_acquire) || (isCancelled && isCancelled())) {
            return result;
        }
        inFlightQueries_[dedupKey] = true;
    }

    struct QueryScopeGuard {
        std::mutex& m;
        std::condition_variable& cv;
        std::unordered_map<std::string, bool>& map;
        const std::string& key;
        ~QueryScopeGuard() {
            {
                const std::lock_guard<std::mutex> lk(m);
                map.erase(key);
            }
            cv.notify_all();
        }
    } guard{queryMutex_, queryCv_, inFlightQueries_, dedupKey};

    auto publishTitle = [&](const CachedIndexEntry& entry) {
        if (outOfficialTitle != nullptr && entry.isHit && !entry.title.empty()) {
            *outOfficialTitle = cleanServiceTitleForDisplay(entry.title);
        }
    };

    CachedIndexEntry indexEntry = readIndexEntry(query.cacheKey);
    if (tryLoadCachedAssetForEntry(indexEntry, query, mode, result, ThumbGenerator::MAX_THUMB_DIM, targetW, targetH,
                sourceVideoPath, isCancelled)) {
        publishTitle(indexEntry);
        return result;
    }

    // Respect negative cache TTL (unless user just added a TMDB key and the previous miss was TVmaze-only).
    if (indexEntry.found && !indexEntry.isHit) {
        const bool upgradeFromNoKey = !tmdbKey.empty() && indexEntry.provider != "tmdb";
        if (!upgradeFromNoKey && (nowEpochSeconds() - indexEntry.checkedAt) < kNegativeCacheTtlSec) {
            return {};
        }
        indexEntry = {};
    }

    detail::ProviderFetchContext ctx{
        query,
        mode,
        tmdbKey,
        targetW,
        targetH,
        sourceVideoPath,
        isCancelled,
        /*gotFreeServerResponse=*/false,
    };
    if (detail::fetchOnlineArtViaProviders(ctx, indexEntry, result)) {
        publishTitle(indexEntry);
        return result;
    }
    return {};
}

void MediaArtService::workerLoop() {
    platform::setCurrentThreadLowPriority();
    for (;;) {
        QueuedJob job;
        std::string tmdbKey;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this]() { return stopping_ || !pending_.empty(); });
            if (stopping_) return;
            job = std::move(pending_.front());
            pending_.pop_front();
            tmdbKey = tmdbApiKey_;
            inFlightCount_++;
        }

        auto finishFlight = [&]() {
            const std::lock_guard<std::mutex> lock(mutex_);
            if (inFlightCount_ > 0) inFlightCount_--;
        };

        auto cancelledFn = [this, wid = job.windowId, gen = job.folderGeneration, tok = job.windowToken]() {
            return isJobCancelled(wid, gen, tok);
        };

        if (cancelledFn()) {
            finishFlight();
            continue;
        }

        try {
            const ParsedMediaQuery preQuery = interrogateVideoMedia(job.path, job.isDirectory);
            if (!preQuery.valid() || cancelledFn()) {
                finishFlight();
                continue;
            }

            const float videoAr = !job.isDirectory
                    ? probeVideoDisplayAspectCached(job.path, /*timeoutMs=*/1000, cancelledFn)
                    : 0.0f;
            if (cancelledFn()) {
                finishFlight();
                continue;
            }
            const ParsedMediaQuery query = interrogateVideoMedia(job.path, job.isDirectory, videoAr);
            if (!query.valid() || cancelledFn()) {
                finishFlight();
                continue;
            }

            // If the item already has local sidecar or embedded cover art, Pass 1 handles it locally
            // with zero network needed; skip hitting the web.
            platform::RgbaBitmap localSidecar = tryLoadLocalSidecarOrEmbeddedArt(
                    job.path, job.isDirectory, job.mode, ThumbGenerator::MAX_THUMB_DIM,
                    /*checkEmbeddedCoverArt=*/true, [videoAr]() { return videoAr; }, cancelledFn);
            if (cancelledFn() || !localSidecar.rgba.empty()) {
                finishFlight();
                continue;
            }

            int targetW = kCardW;
            int targetH = kCardH;
            if (!job.isDirectory && job.mode == MediaArtMode::LandscapeCard && videoAr > 0.2f) {
                computeDimsForAspect(videoAr, ThumbGenerator::MAX_THUMB_DIM, targetW, targetH);
            }

            // Otherwise resolve from ~/.epsydo/media/ cache or online fetch and publish to ExplorerWindow;
            // ExplorerWindow skips re-uploading if Pass 1 (ThumbGenerator) already uploaded media art for this slot.
            std::string officialTitle;
            const std::filesystem::path srcVideo = !job.isDirectory ? job.path : std::filesystem::path{};
            platform::RgbaBitmap art = fetchOrLoadOnlineArt(
                    query, job.mode, tmdbKey, targetW, targetH, cancelledFn, &officialTitle, srcVideo);
            if (cancelledFn() || art.rgba.empty() || art.width <= 0 || art.height <= 0 ||
                art.width > ThumbGenerator::MAX_THUMB_DIM || art.height > ThumbGenerator::MAX_THUMB_DIM) {
                finishFlight();
                continue;
            }
            // Unless we are rendering a vertical Movie Poster override, always preserve the video's
            // exact native display aspect ratio.
            if (!job.isDirectory && job.mode == MediaArtMode::LandscapeCard && videoAr > 0.2f &&
                (art.width != targetW || art.height != targetH)) {
                fitBitmapToTargetAspect(art, videoAr, ThumbGenerator::MAX_THUMB_DIM);
            }

            CompletedThumb done;
            done.folderGeneration = job.folderGeneration;
            done.fileIndex = job.fileIndex;
            done.width = art.width;
            done.height = art.height;
            done.isFullFrameThumb = true;
            done.fromMediaArt = true;
            done.freshlyGenerated = true;
            done.isMoviePoster = (job.mode == MediaArtMode::MoviePoster);
            done.bottomIsLight = computeBottomIsLightForRgba(
                    art.rgba.data(), art.width, art.height, job.bgR, job.bgG, job.bgB);
            done.colorMask = computeDominantColorMask(art.rgba.data(), art.width, art.height);
            done.mediaTitle = std::move(officialTitle);
            done.mips = ThumbGenerator::buildMipChain(
                    art.rgba.data(), art.width, art.height, /*opaqueEdgeClamp=*/true);

            if (!done.mips.empty() && !cancelledFn()) {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (!stopping_) {
                    const auto tokIt = windowTokens_.find(job.windowId);
                    const auto genIt = windowActiveGen_.find(job.windowId);
                    if (tokIt != windowTokens_.end() && tokIt->second == job.windowToken &&
                        genIt != windowActiveGen_.end() && genIt->second == job.folderGeneration) {
                        completed_.push_back({job.windowId, job.mode, std::move(done)});
                    }
                }
            }
        } catch (...) {
            // Never let a malformed remote payload or I/O error terminate the background worker.
        }

        finishFlight();
    }
}

}  // namespace media_art
