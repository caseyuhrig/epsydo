#include "media_art.h"

#include "file_utils.h"
#include "image_io.h"
#include "logging.h"
#include "media_decode.h"
#include "platform.h"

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
namespace {

constexpr int kCardW = 512;
constexpr int kCardH = 288;
constexpr int64_t kNegativeCacheTtlSec = 7ll * 24ll * 3600ll;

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

// --- Image Compositing Helpers ---
std::vector<uint8_t> coverCropResizeRgba(
        const uint8_t* src, const int srcW, const int srcH, const int dstW, const int dstH) {
    if (src == nullptr || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return {};
    const double srcAr = static_cast<double>(srcW) / static_cast<double>(srcH);
    const double dstAr = static_cast<double>(dstW) / static_cast<double>(dstH);

    int cropW = srcW;
    int cropH = srcH;
    if (srcAr > dstAr * 1.005) {
        cropW = std::clamp(static_cast<int>(std::lround(static_cast<double>(srcH) * dstAr)), 1, srcW);
    } else if (srcAr < dstAr * 0.995) {
        cropH = std::clamp(static_cast<int>(std::lround(static_cast<double>(srcW) / dstAr)), 1, srcH);
    }
    const int cropX = (srcW - cropW) / 2;
    const int cropY = (srcH - cropH) / 2;

    if (cropW == srcW && cropH == srcH) {
        if (srcW == dstW && srcH == dstH) {
            return std::vector<uint8_t>(src, src + static_cast<size_t>(srcW) * static_cast<size_t>(srcH) * 4u);
        }
        return resizeRgbaSrgb(src, srcW, srcH, dstW, dstH);
    }

    std::vector<uint8_t> cropped(static_cast<size_t>(cropW) * static_cast<size_t>(cropH) * 4u);
    const size_t rowBytes = static_cast<size_t>(cropW) * 4u;
    for (int y = 0; y < cropH; y++) {
        std::memcpy(
                cropped.data() + static_cast<size_t>(y) * rowBytes,
                src + (static_cast<size_t>(cropY + y) * static_cast<size_t>(srcW) + static_cast<size_t>(cropX)) * 4u,
                rowBytes);
    }
    if (cropW == dstW && cropH == dstH) return cropped;
    return resizeRgbaSrgb(cropped.data(), cropW, cropH, dstW, dstH);
}

void boxBlurSeparableRgba(std::vector<uint8_t>& rgba, const int w, const int h, const int radius) {
    if (rgba.empty() || w <= 1 || h <= 1 || radius <= 0) return;
    std::vector<uint8_t> tmp(rgba.size());
    const int diameter = radius * 2 + 1;

    // Horizontal pass.
    for (int y = 0; y < h; y++) {
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
        int sumR = 0, sumG = 0, sumB = 0;
        for (int dx = -radius; dx <= radius; dx++) {
            const int sx = std::clamp(dx, 0, w - 1);
            const size_t o = row + static_cast<size_t>(sx) * 4u;
            sumR += rgba[o + 0];
            sumG += rgba[o + 1];
            sumB += rgba[o + 2];
        }
        for (int x = 0; x < w; x++) {
            const size_t o = row + static_cast<size_t>(x) * 4u;
            tmp[o + 0] = static_cast<uint8_t>(sumR / diameter);
            tmp[o + 1] = static_cast<uint8_t>(sumG / diameter);
            tmp[o + 2] = static_cast<uint8_t>(sumB / diameter);
            tmp[o + 3] = 255;

            const int remX = std::clamp(x - radius, 0, w - 1);
            const int addX = std::clamp(x + radius + 1, 0, w - 1);
            const size_t ro = row + static_cast<size_t>(remX) * 4u;
            const size_t ao = row + static_cast<size_t>(addX) * 4u;
            sumR += static_cast<int>(rgba[ao + 0]) - static_cast<int>(rgba[ro + 0]);
            sumG += static_cast<int>(rgba[ao + 1]) - static_cast<int>(rgba[ro + 1]);
            sumB += static_cast<int>(rgba[ao + 2]) - static_cast<int>(rgba[ro + 2]);
        }
    }

    // Vertical pass.
    for (int x = 0; x < w; x++) {
        int sumR = 0, sumG = 0, sumB = 0;
        for (int dy = -radius; dy <= radius; dy++) {
            const int sy = std::clamp(dy, 0, h - 1);
            const size_t o = (static_cast<size_t>(sy) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            sumR += tmp[o + 0];
            sumG += tmp[o + 1];
            sumB += tmp[o + 2];
        }
        for (int y = 0; y < h; y++) {
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            rgba[o + 0] = static_cast<uint8_t>(sumR / diameter);
            rgba[o + 1] = static_cast<uint8_t>(sumG / diameter);
            rgba[o + 2] = static_cast<uint8_t>(sumB / diameter);
            rgba[o + 3] = 255;

            const int remY = std::clamp(y - radius, 0, h - 1);
            const int addY = std::clamp(y + radius + 1, 0, h - 1);
            const size_t ro = (static_cast<size_t>(remY) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            const size_t ao = (static_cast<size_t>(addY) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            sumR += static_cast<int>(tmp[ao + 0]) - static_cast<int>(tmp[ro + 0]);
            sumG += static_cast<int>(tmp[ao + 1]) - static_cast<int>(tmp[ro + 1]);
            sumB += static_cast<int>(tmp[ao + 2]) - static_cast<int>(tmp[ro + 2]);
        }
    }
}

void boxBlurAlpha(std::vector<uint8_t>& alpha, const int w, const int h, const int radius) {
    if (alpha.empty() || w <= 1 || h <= 1 || radius <= 0) return;
    std::vector<uint8_t> tmp(alpha.size());
    const int diameter = radius * 2 + 1;

    for (int y = 0; y < h; y++) {
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(w);
        int sum = 0;
        for (int dx = -radius; dx <= radius; dx++) {
            sum += alpha[row + static_cast<size_t>(std::clamp(dx, 0, w - 1))];
        }
        for (int x = 0; x < w; x++) {
            tmp[row + static_cast<size_t>(x)] = static_cast<uint8_t>(sum / diameter);
            sum += static_cast<int>(alpha[row + static_cast<size_t>(std::clamp(x + radius + 1, 0, w - 1))]) -
                   static_cast<int>(alpha[row + static_cast<size_t>(std::clamp(x - radius, 0, w - 1))]);
        }
    }
    for (int x = 0; x < w; x++) {
        int sum = 0;
        for (int dy = -radius; dy <= radius; dy++) {
            sum += tmp[static_cast<size_t>(std::clamp(dy, 0, h - 1)) * static_cast<size_t>(w) + static_cast<size_t>(x)];
        }
        for (int y = 0; y < h; y++) {
            alpha[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] =
                    static_cast<uint8_t>(sum / diameter);
            sum += static_cast<int>(tmp[static_cast<size_t>(std::clamp(y + radius + 1, 0, h - 1)) * static_cast<size_t>(w) + static_cast<size_t>(x)]) -
                   static_cast<int>(tmp[static_cast<size_t>(std::clamp(y - radius, 0, h - 1)) * static_cast<size_t>(w) + static_cast<size_t>(x)]);
        }
    }
}

platform::RgbaBitmap fitImageToMaxDim(const LoadedImage& img, const int maxDim) {
    platform::RgbaBitmap out;
    if (img.pixels == nullptr || img.width <= 0 || img.height <= 0 || maxDim <= 0) return out;
    const double scale = std::min(1.0,
            static_cast<double>(maxDim) / static_cast<double>(std::max(img.width, img.height)));
    const int dstW = std::clamp(static_cast<int>(std::lround(img.width * scale)), 1, maxDim);
    const int dstH = std::clamp(static_cast<int>(std::lround(img.height * scale)), 1, maxDim);
    if (dstW == img.width && dstH == img.height) {
        const size_t bytes = static_cast<size_t>(dstW) * static_cast<size_t>(dstH) * 4u;
        out.rgba.assign(img.pixels, img.pixels + bytes);
    } else {
        out.rgba = resizeRgbaSrgb(img.pixels, img.width, img.height, dstW, dstH);
    }
    out.width = dstW;
    out.height = dstH;
    out.isThumbnail = true;
    return out;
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
            const std::filesystem::path cand = dir / pathFromUtf8(stem + ext);
            std::error_code ec;
            if (std::filesystem::is_regular_file(cand, ec) && !ec) {
                return cand;
            }
        }
    }
    return {};
}

// --- Local Index & Media Cache Disk Storage ---
struct CachedIndexEntry {
    bool found = false;
    bool isHit = false;
    int64_t checkedAt = 0;
    std::string provider;     // "tmdb" or "tvmaze"
    std::string mediaType;    // "movie" or "tv"
    std::string mediaId;      // numeric ID as string
    std::string title;
};

int64_t nowEpochSeconds() {
    return static_cast<int64_t>(std::time(nullptr));
}

std::filesystem::path indexFilePathForKey(const std::string& cacheKey) {
    return mediaCacheRootDir() / "index" / pathFromUtf8(hexHash64(cacheKey) + ".json");
}

std::filesystem::path assetDirFor(
        const std::string& provider, const std::string& mediaType, const std::string& mediaId) {
    return mediaCacheRootDir() / pathFromUtf8(provider) / pathFromUtf8(mediaType + "-" + mediaId);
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
        const int targetW = kCardW,
        const int targetH = kCardH,
        const std::filesystem::path& sourceVideoPath = {},
        const std::function<bool()>& isCancelled = {}) {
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
        const std::filesystem::path epPath = dir / pathFromUtf8(episodeStillFilename(*query.season, *query.episode));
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

// --- TMDB HTTP Helpers ---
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

// Picks the highest-scoring TMDB image path from an array (backdrops / logos / posters).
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
            // Skip SVG logos (stb_image can't rasterize SVG); TMDB serves PNGs via /w500/<stem>.png too,
            // but preferring native .png avoids surprises.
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

bool fetchAndCacheTmdb(
        const ParsedMediaQuery& query,
        const MediaArtMode mode,
        const std::string& apiKey,
        const int targetW,
        const int targetH,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap,
        const std::function<bool()>& isCancelled) {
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
            // Retry without year if year-filtered search returned nothing; don't negative-cache network/auth errors.
            return false;
        }
        JsonValue root;
        if (!parseJsonBytes(resp.body, root) || !root.isObject()) return false;
        const JsonValue* results = root.get("results");
        if ((results == nullptr || !results->isArray() || results->arrVal.empty()) && query.year.has_value()) {
            // Retry without year constraint in case release year differed by ±1.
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

        // Pick best matching result (preferring exact title + popularity).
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
    const int cardW = std::clamp(targetW, 32, ThumbGenerator::MAX_THUMB_DIM);
    const int cardH = std::clamp(targetH, 32, ThumbGenerator::MAX_THUMB_DIM);

    // Check if the specific requested asset already exists on disk before calling /images.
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

    // For TV episodes in Landscape mode, reuse or fetch the official 16:9 episode still
    // and overlay the show's mini-poster in the top-left corner (2/3 height).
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

    // Fetch /images for titled backdrops, textless backdrops, transparent logos, and posters.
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

    // 1) Movie Poster Override mode: download & cache vertical poster.png.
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
        // Fallback to backdrop if no poster exists.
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

    // 2) Default 16:9 Landscape Card Cascade:
    //    (a) Localized 16:9 backdrop with studio title art baked in
    //    (b) Clean 16:9 backdrop + composited official transparent PNG title logo
    //    (c) Blurred 16:9 backdrop (or blurred poster) + framed sharp 2:3 poster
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
            // Also save poster.png while we already have it in memory so toggling Movie Posters is instant!
            platform::RgbaBitmap fittedPoster = fitImageToMaxDim(posterImg, ThumbGenerator::MAX_THUMB_DIM);
            if (!fittedPoster.rgba.empty()) {
                writePngFileAtomic(posterPath, fittedPoster.rgba.data(), fittedPoster.width, fittedPoster.height);
            }
            if (bdImg.pixels != nullptr && bdImg.width > 0 && bdImg.height > 0) {
                // Save raw scene backdrop and overlay the 2/3-height mini-poster cleanly in the top-left corner.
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

// --- Zero-Key TVmaze Fallback (TV Shows & Episodes work out of the box with no API key!) ---
bool fetchAndCacheTvMaze(
        const ParsedMediaQuery& query,
        const MediaArtMode mode,
        const int targetW,
        const int targetH,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap,
        const std::function<bool()>& isCancelled) {
    if (query.kind != MediaQueryKind::TvShow && query.kind != MediaQueryKind::TvEpisode) {
        return false;
    }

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
    const int cardW = std::clamp(targetW, 32, ThumbGenerator::MAX_THUMB_DIM);
    const int cardH = std::clamp(targetH, 32, ThumbGenerator::MAX_THUMB_DIM);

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

    // For TV episodes in Landscape mode, reuse or fetch the episode still and overlay
    // the show's mini-poster cleanly in the top-left corner (2/3 height).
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

    // Ensure poster is cached for MoviePoster mode or show-level card fallback.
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
        const std::filesystem::path& sourceVideoPath = {},
        const int targetW = kCardW,
        const int targetH = kCardH,
        const std::function<bool()>& isCancelled = {}) {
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

    // Prefer an actual scored scene frame from the movie file + top-left mini-poster when available.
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

// --- Zero-Key Apple iTunes Search API Fallback for Movies ---
bool fetchAndCacheItunesMovie(
        const ParsedMediaQuery& query,
        const MediaArtMode mode,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap,
        const std::function<bool()>& isCancelled,
        bool& outGotServerResponse,
        const std::filesystem::path& sourceVideoPath = {},
        const int targetW = kCardW,
        const int targetH = kCardH) {
    if (query.kind != MediaQueryKind::Movie) return false;

    const std::string searchUrl =
            "https://itunes.apple.com/search?media=movie&entity=movie&limit=8&term=" + urlEncode(query.title);
    const platform::HttpResponse resp = platform::httpGet(searchUrl, 8000, {}, isCancelled);
    if (isCancelled && isCancelled()) return false;
    if (!resp.ok()) return false;
    outGotServerResponse = true;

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
        // Strip trailing " (1999)" that iTunes sometimes appends to trackName.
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

    // Upgrade Apple's 100x100bb thumbnail URL to crisp 600x900bb movie poster artwork.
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
    if (!savePosterAndCardFromImage(posterImg, dir, mode, outBitmap, sourceVideoPath, targetW, targetH, isCancelled)) {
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

// --- Zero-Key Wikipedia REST API Fallback for New/Documentary Movies ---
bool fetchAndCacheWikipediaMovie(
        const ParsedMediaQuery& query,
        const MediaArtMode mode,
        CachedIndexEntry& indexEntry,
        platform::RgbaBitmap& outBitmap,
        const std::function<bool()>& isCancelled,
        bool& outGotServerResponse,
        const std::filesystem::path& sourceVideoPath = {},
        const int targetW = kCardW,
        const int targetH = kCardH) {
    if (query.kind != MediaQueryKind::Movie) return false;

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
            outGotServerResponse = true;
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
        if (!savePosterAndCardFromImage(posterImg, dir, mode, outBitmap, sourceVideoPath, targetW, targetH, isCancelled)) {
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

bool computeBottomIsLightForRgba(
        const uint8_t* rgba, const int w, const int h,
        const uint8_t bgR, const uint8_t bgG, const uint8_t bgB) {
    if (rgba == nullptr || w <= 0 || h <= 0) return false;
    const int yStart = std::max(0, h - std::max(1, (h * 24) / 100));
    double lumSum = 0.0;
    size_t count = 0;
    for (int y = yStart; y < h; y++) {
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
        for (int x = 0; x < w; x++) {
            const size_t o = rowOff + static_cast<size_t>(x) * 4u;
            const double a = static_cast<double>(rgba[o + 3]) / 255.0;
            const double r = (rgba[o + 0] * a + bgR * (1.0 - a)) / 255.0;
            const double g = (rgba[o + 1] * a + bgG * (1.0 - a)) / 255.0;
            const double b = (rgba[o + 2] * a + bgB * (1.0 - a)) / 255.0;
            lumSum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
            count++;
        }
    }
    return count > 0 && (lumSum / static_cast<double>(count)) > 0.50;
}

}  // namespace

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

std::vector<uint8_t> composeLandscapeCardWithLogo(
        const uint8_t* backdropRgba, const int backdropW, const int backdropH,
        const uint8_t* logoRgba, const int logoW, const int logoH,
        const int outW, const int outH) {
    if (backdropRgba == nullptr || backdropW <= 0 || backdropH <= 0 || outW <= 0 || outH <= 0) {
        return {};
    }
    std::vector<uint8_t> canvas = coverCropResizeRgba(backdropRgba, backdropW, backdropH, outW, outH);
    if (canvas.empty()) return {};

    // Subtle dark gradient vignette along the bottom/lower-left so title logos remain crisp.
    for (int y = 0; y < outH; y++) {
        const float ny = static_cast<float>(y) / static_cast<float>(std::max(1, outH - 1));
        const float vGrad = std::clamp((ny - 0.35f) / 0.65f, 0.0f, 1.0f);
        const float vDark = vGrad * vGrad * 0.66f;
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(outW) * 4u;
        for (int x = 0; x < outW; x++) {
            const float nx = static_cast<float>(x) / static_cast<float>(std::max(1, outW - 1));
            const float leftBoost = (1.0f - std::clamp(nx / 0.75f, 0.0f, 1.0f)) * vGrad * 0.18f;
            const float darken = 1.0f - std::clamp(vDark + leftBoost, 0.0f, 0.76f);
            const size_t o = row + static_cast<size_t>(x) * 4u;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * darken));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * darken));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * darken));
            canvas[o + 3] = 255;
        }
    }

    if (logoRgba == nullptr || logoW <= 0 || logoH <= 0) {
        return canvas;
    }

    // Fit transparent logo cleanly inside lower area.
    const int maxLogoW = std::max(16, (outW * 68) / 100);
    const int maxLogoH = std::max(16, (outH * 38) / 100);
    const double scale = std::min(
            static_cast<double>(maxLogoW) / static_cast<double>(logoW),
            static_cast<double>(maxLogoH) / static_cast<double>(logoH));
    const int dstLogoW = std::clamp(static_cast<int>(std::lround(logoW * scale)), 1, maxLogoW);
    const int dstLogoH = std::clamp(static_cast<int>(std::lround(logoH * scale)), 1, maxLogoH);
    const std::vector<uint8_t> resizedLogo = resizeRgbaSrgb(logoRgba, logoW, logoH, dstLogoW, dstLogoH);
    if (resizedLogo.empty()) return canvas;

    // Anchor lower-left (or centered if logo is very wide).
    const float logoAr = static_cast<float>(dstLogoW) / static_cast<float>(std::max(1, dstLogoH));
    const int marginX = std::max(10, outW / 20);
    const int marginY = std::max(10, outH / 14);
    const int ox = (logoAr > 2.6f) ? ((outW - dstLogoW) / 2) : marginX;
    const int oy = std::max(4, outH - marginY - dstLogoH);

    // Build soft drop-shadow alpha mask around the logo silhouette.
    const int pad = 8;
    const int shW = dstLogoW + pad * 2;
    const int shH = dstLogoH + pad * 2;
    std::vector<uint8_t> shadowAlpha(static_cast<size_t>(shW) * static_cast<size_t>(shH), 0);
    for (int y = 0; y < dstLogoH; y++) {
        for (int x = 0; x < dstLogoW; x++) {
            shadowAlpha[static_cast<size_t>(y + pad) * static_cast<size_t>(shW) + static_cast<size_t>(x + pad)] =
                    resizedLogo[(static_cast<size_t>(y) * static_cast<size_t>(dstLogoW) + static_cast<size_t>(x)) * 4u + 3u];
        }
    }
    boxBlurAlpha(shadowAlpha, shW, shH, 3);
    boxBlurAlpha(shadowAlpha, shW, shH, 3);

    // Composite shadow offset by (0, +2).
    for (int y = 0; y < shH; y++) {
        const int dy = oy - pad + y + 2;
        if (dy < 0 || dy >= outH) continue;
        for (int x = 0; x < shW; x++) {
            const int dx = ox - pad + x;
            if (dx < 0 || dx >= outW) continue;
            const float sa = (static_cast<float>(shadowAlpha[static_cast<size_t>(y) * static_cast<size_t>(shW) + static_cast<size_t>(x)]) / 255.0f) * 0.58f;
            if (sa <= 1e-4f) continue;
            const size_t o = (static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx)) * 4u;
            const float inv = 1.0f - sa;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * inv));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * inv));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * inv));
        }
    }

    // Alpha-blend logo cleanly over canvas.
    for (int y = 0; y < dstLogoH; y++) {
        const int dy = oy + y;
        if (dy < 0 || dy >= outH) continue;
        for (int x = 0; x < dstLogoW; x++) {
            const int dx = ox + x;
            if (dx < 0 || dx >= outW) continue;
            const size_t so = (static_cast<size_t>(y) * static_cast<size_t>(dstLogoW) + static_cast<size_t>(x)) * 4u;
            const float sa = static_cast<float>(resizedLogo[so + 3]) / 255.0f;
            if (sa <= 1e-4f) continue;
            const size_t doff = (static_cast<size_t>(dy) * static_cast<size_t>(outW) + static_cast<size_t>(dx)) * 4u;
            const float inv = 1.0f - sa;
            canvas[doff + 0] = static_cast<uint8_t>(std::clamp(std::lround(resizedLogo[so + 0] * sa + canvas[doff + 0] * inv), 0l, 255l));
            canvas[doff + 1] = static_cast<uint8_t>(std::clamp(std::lround(resizedLogo[so + 1] * sa + canvas[doff + 1] * inv), 0l, 255l));
            canvas[doff + 2] = static_cast<uint8_t>(std::clamp(std::lround(resizedLogo[so + 2] * sa + canvas[doff + 2] * inv), 0l, 255l));
            canvas[doff + 3] = 255;
        }
    }
    return canvas;
}

std::vector<uint8_t> composeLandscapeCardFromPoster(
        const uint8_t* backdropRgba, const int backdropW, const int backdropH,
        const uint8_t* posterRgba, const int posterW, const int posterH,
        const int outW, const int outH) {
    if (posterRgba == nullptr || posterW <= 0 || posterH <= 0 || outW <= 0 || outH <= 0) {
        return {};
    }

    const uint8_t* bgSrc = (backdropRgba != nullptr && backdropW > 0 && backdropH > 0) ? backdropRgba : posterRgba;
    const int bgSrcW = (backdropRgba != nullptr && backdropW > 0 && backdropH > 0) ? backdropW : posterW;
    const int bgSrcH = (backdropRgba != nullptr && backdropW > 0 && backdropH > 0) ? backdropH : posterH;

    // Blur on a half-resolution canvas (fast ~1ms) and upscale smoothly to outW x outH.
    const int blurW = std::max(32, outW / 2);
    const int blurH = std::max(18, outH / 2);
    std::vector<uint8_t> blurred = coverCropResizeRgba(bgSrc, bgSrcW, bgSrcH, blurW, blurH);
    if (blurred.empty()) return {};
    boxBlurSeparableRgba(blurred, blurW, blurH, 7);
    boxBlurSeparableRgba(blurred, blurW, blurH, 7);
    boxBlurSeparableRgba(blurred, blurW, blurH, 5);

    std::vector<uint8_t> canvas = resizeRgbaSrgb(blurred.data(), blurW, blurH, outW, outH);
    if (canvas.empty()) return {};

    // Darken & add subtle vignette so the sharp foreground poster pops cleanly.
    for (int y = 0; y < outH; y++) {
        const float ny = (static_cast<float>(y) / static_cast<float>(std::max(1, outH - 1))) * 2.0f - 1.0f;
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(outW) * 4u;
        for (int x = 0; x < outW; x++) {
            const float nx = (static_cast<float>(x) / static_cast<float>(std::max(1, outW - 1))) * 2.0f - 1.0f;
            const float dist2 = std::min(1.5f, nx * nx * 0.65f + ny * ny * 0.65f);
            const float mul = std::clamp(0.56f - dist2 * 0.16f, 0.22f, 0.56f);
            const size_t o = row + static_cast<size_t>(x) * 4u;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * mul));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * mul));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * mul));
            canvas[o + 3] = 255;
        }
    }

    // Fit crisp foreground poster cleanly with breathing room top & bottom.
    const int maxPosterH = std::max(32, (outH * 88) / 100);
    const int maxPosterW = std::max(32, (outW * 52) / 100);
    const double scale = std::min(
            static_cast<double>(maxPosterW) / static_cast<double>(posterW),
            static_cast<double>(maxPosterH) / static_cast<double>(posterH));
    const int pw = std::clamp(static_cast<int>(std::lround(posterW * scale)), 1, maxPosterW);
    const int ph = std::clamp(static_cast<int>(std::lround(posterH * scale)), 1, maxPosterH);
    const std::vector<uint8_t> fg = resizeRgbaSrgb(posterRgba, posterW, posterH, pw, ph);
    if (fg.empty()) return canvas;

    const int ox = (outW - pw) / 2;
    const int oy = (outH - ph) / 2;

    // Soft drop shadow behind framed poster.
    constexpr int kShadowSpread = 14;
    for (int y = std::max(0, oy - kShadowSpread); y < std::min(outH, oy + ph + kShadowSpread + 4); y++) {
        for (int x = std::max(0, ox - kShadowSpread); x < std::min(outW, ox + pw + kShadowSpread); x++) {
            const int dx = (x < ox) ? (ox - x) : ((x >= ox + pw) ? (x - (ox + pw - 1)) : 0);
            const int dy = (y < oy + 3) ? ((oy + 3) - y) : ((y >= oy + ph + 3) ? (y - (oy + ph + 2)) : 0);
            if (dx == 0 && dy == 0) continue;
            const float dist = std::hypot(static_cast<float>(dx), static_cast<float>(dy));
            if (dist >= static_cast<float>(kShadowSpread)) continue;
            const float t = 1.0f - dist / static_cast<float>(kShadowSpread);
            const float sa = t * t * 0.62f;
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(outW) + static_cast<size_t>(x)) * 4u;
            const float inv = 1.0f - sa;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * inv));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * inv));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * inv));
        }
    }

    // Blit crisp foreground poster + subtle 1px translucent light rim.
    for (int y = 0; y < ph; y++) {
        const size_t sRow = static_cast<size_t>(y) * static_cast<size_t>(pw) * 4u;
        const size_t dRow = (static_cast<size_t>(oy + y) * static_cast<size_t>(outW) + static_cast<size_t>(ox)) * 4u;
        for (int x = 0; x < pw; x++) {
            const size_t so = sRow + static_cast<size_t>(x) * 4u;
            const size_t doff = dRow + static_cast<size_t>(x) * 4u;
            const bool isBorder = (x == 0 || y == 0 || x == pw - 1 || y == ph - 1);
            if (isBorder) {
                canvas[doff + 0] = static_cast<uint8_t>(std::min(255, static_cast<int>(fg[so + 0]) * 82 / 100 + 46));
                canvas[doff + 1] = static_cast<uint8_t>(std::min(255, static_cast<int>(fg[so + 1]) * 82 / 100 + 46));
                canvas[doff + 2] = static_cast<uint8_t>(std::min(255, static_cast<int>(fg[so + 2]) * 82 / 100 + 46));
            } else {
                canvas[doff + 0] = fg[so + 0];
                canvas[doff + 1] = fg[so + 1];
                canvas[doff + 2] = fg[so + 2];
            }
            canvas[doff + 3] = 255;
        }
    }
    return canvas;
}

std::vector<uint8_t> composeSceneWithCornerPoster(
        const uint8_t* sceneRgba, const int sceneW, const int sceneH,
        const uint8_t* posterRgba, const int posterW, const int posterH,
        const int outW, const int outH) {
    if (sceneRgba == nullptr || sceneW <= 0 || sceneH <= 0 || outW <= 0 || outH <= 0) {
        return {};
    }
    std::vector<uint8_t> canvas = coverCropResizeRgba(sceneRgba, sceneW, sceneH, outW, outH);
    if (canvas.empty() || posterRgba == nullptr || posterW <= 0 || posterH <= 0) {
        return canvas;
    }

    // Mini-poster sits in the top-left corner at 2/3 of the thumbnail height.
    const int margin = std::clamp(outH / 22, 6, 14);
    const int dstH = std::clamp((outH * 2) / 3, 24, std::max(24, outH - margin * 2));
    const float srcAr = static_cast<float>(posterW) / static_cast<float>(posterH);
    const float clampedAr = std::clamp(srcAr, 0.50f, 0.80f);
    const int maxW = std::max(16, (outW * 42) / 100);
    const int dstW = std::clamp(static_cast<int>(std::lround(static_cast<float>(dstH) * clampedAr)), 16, maxW);

    const std::vector<uint8_t> mini = coverCropResizeRgba(posterRgba, posterW, posterH, dstW, dstH);
    if (mini.empty()) return canvas;

    const int ox = margin;
    const int oy = margin;

    // 1. Soft drop shadow behind the sharp rectangular top-left mini-poster.
    constexpr int kShadowSpread = 10;
    const int sy0 = std::max(0, oy - kShadowSpread);
    const int sy1 = std::min(outH, oy + dstH + kShadowSpread + 4);
    const int sx0 = std::max(0, ox - kShadowSpread);
    const int sx1 = std::min(outW, ox + dstW + kShadowSpread + 3);
    for (int y = sy0; y < sy1; y++) {
        for (int x = sx0; x < sx1; x++) {
            const int sx = x - 2;
            const int sy = y - 3;
            const int dx = (sx < ox) ? (ox - sx) : ((sx >= ox + dstW) ? (sx - (ox + dstW - 1)) : 0);
            const int dy = (sy < oy) ? (oy - sy) : ((sy >= oy + dstH) ? (sy - (oy + dstH - 1)) : 0);
            if (dx == 0 && dy == 0) continue;
            const float dist = std::hypot(static_cast<float>(dx), static_cast<float>(dy));
            if (dist >= static_cast<float>(kShadowSpread)) continue;
            const float t = 1.0f - (dist / static_cast<float>(kShadowSpread));
            const float sa = t * t * 0.64f;
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(outW) + static_cast<size_t>(x)) * 4u;
            const float inv = 1.0f - sa;
            canvas[o + 0] = static_cast<uint8_t>(std::lround(canvas[o + 0] * inv));
            canvas[o + 1] = static_cast<uint8_t>(std::lround(canvas[o + 1] * inv));
            canvas[o + 2] = static_cast<uint8_t>(std::lround(canvas[o + 2] * inv));
        }
    }

    // 2. Blit crisp rectangular mini-poster directly (no rounded corners, no border line).
    for (int y = 0; y < dstH; y++) {
        const int dy = oy + y;
        if (dy < 0 || dy >= outH) continue;
        const size_t sRow = static_cast<size_t>(y) * static_cast<size_t>(dstW) * 4u;
        const size_t dRow = static_cast<size_t>(dy) * static_cast<size_t>(outW) * 4u;
        for (int x = 0; x < dstW; x++) {
            const int dx = ox + x;
            if (dx < 0 || dx >= outW) continue;
            const size_t so = sRow + static_cast<size_t>(x) * 4u;
            const size_t doff = dRow + static_cast<size_t>(dx) * 4u;
            canvas[doff + 0] = mini[so + 0];
            canvas[doff + 1] = mini[so + 1];
            canvas[doff + 2] = mini[so + 2];
            canvas[doff + 3] = 255;
        }
    }
    return canvas;
}

// Computes exact thumbnail dimensions inside maxDim matching targetAr (e.g. the video's true aspect ratio).
void computeDimsForAspect(const float targetAr, const int maxDim, int& outW, int& outH) {
    const float ar = (targetAr > 0.2f && targetAr < 5.0f) ? targetAr : (16.0f / 9.0f);
    if (ar >= 1.0f) {
        outW = maxDim;
        outH = std::clamp(static_cast<int>(std::lround(static_cast<float>(maxDim) / ar)), 32, maxDim);
    } else {
        outH = maxDim;
        outW = std::clamp(static_cast<int>(std::lround(static_cast<float>(maxDim) * ar)), 32, maxDim);
    }
}

// Re-crops/resizes a loaded bitmap to match a target video aspect ratio if it differs noticeably.
void fitBitmapToTargetAspect(platform::RgbaBitmap& bmp, const float targetAr, const int maxDim) {
    if (bmp.rgba.empty() || bmp.width <= 0 || bmp.height <= 0 || targetAr <= 0.2f) return;
    int dstW = 0, dstH = 0;
    computeDimsForAspect(targetAr, maxDim, dstW, dstH);
    const float curAr = static_cast<float>(bmp.width) / static_cast<float>(bmp.height);
    if (std::abs(curAr - targetAr) <= 0.03f && bmp.width == dstW && bmp.height == dstH) {
        return;
    }
    std::vector<uint8_t> fitted = coverCropResizeRgba(bmp.rgba.data(), bmp.width, bmp.height, dstW, dstH);
    if (!fitted.empty()) {
        bmp.rgba = std::move(fitted);
        bmp.width = dstW;
        bmp.height = dstH;
    }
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
        if (tryPng(dir / pathFromUtf8(episodeStillFilename(*query.season, *query.episode)))) {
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

    if (!tmdbKey.empty()) {
        if (fetchAndCacheTmdb(query, mode, tmdbKey, targetW, targetH, indexEntry, result, isCancelled)) {
            publishTitle(indexEntry);
            return result;
        }
        if (isCancelled && isCancelled()) return {};
    }

    // Zero-key TVmaze fallback for TV shows & episodes.
    if (query.kind == MediaQueryKind::TvShow || query.kind == MediaQueryKind::TvEpisode) {
        if (fetchAndCacheTvMaze(query, mode, targetW, targetH, indexEntry, result, isCancelled)) {
            publishTitle(indexEntry);
            return result;
        }
    }

    // Zero-key Apple iTunes + Wikipedia fallback for movies (no API key required).
    if (query.kind == MediaQueryKind::Movie) {
        bool gotServerResponse = false;
        if (fetchAndCacheItunesMovie(query, mode, indexEntry, result, isCancelled, gotServerResponse,
                    sourceVideoPath, targetW, targetH)) {
            publishTitle(indexEntry);
            return result;
        }
        if (isCancelled && isCancelled()) return {};
        if (fetchAndCacheWikipediaMovie(query, mode, indexEntry, result, isCancelled, gotServerResponse,
                    sourceVideoPath, targetW, targetH)) {
            publishTitle(indexEntry);
            return result;
        }
        if (isCancelled && isCancelled()) return {};
        // Only record a negative cache entry when at least one provider actually responded (not when offline/timed out).
        if (gotServerResponse && !indexEntry.found) {
            indexEntry.found = true;
            indexEntry.isHit = false;
            indexEntry.checkedAt = nowEpochSeconds();
            indexEntry.provider = "free";
            writeIndexEntry(query.cacheKey, indexEntry);
        }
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
