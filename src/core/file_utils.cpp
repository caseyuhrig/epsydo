#include "core/file_utils.hpp"

#include "platform/platform.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <thread>
#include <utility>

namespace file_utils {
namespace {

std::atomic<uint64_t> gTempFileNonce{0};

bool isImageLowerExt(const std::string_view ext) {
    if (ext.empty()) return false;
    const auto& supported = supportedImageExtensions();
    return std::find(supported.begin(), supported.end(), ext) != supported.end();
}

bool isVideoLowerExt(const std::string_view ext) {
    if (ext.empty()) return false;
    static constexpr std::array<std::string_view, 19> kVideoExtensions = {
            ".mp4", ".m4v", ".mov", ".mkv", ".webm", ".avi", ".wmv", ".flv",
            ".mpg", ".mpeg", ".ts", ".m2ts", ".mts", ".3gp", ".ogv", ".vob",
            ".asf", ".rmvb", ".divx",
    };
    return std::find(kVideoExtensions.begin(), kVideoExtensions.end(), ext) != kVideoExtensions.end();
}

bool isAudioLowerExt(const std::string_view ext) {
    if (ext.empty()) return false;
    static constexpr std::array<std::string_view, 15> kAudioExtensions = {
            ".mp3", ".wav", ".flac", ".ogg", ".opus", ".m4a", ".aac", ".wma",
            ".aiff", ".aif", ".alac", ".ape", ".wv", ".mka", ".amr",
    };
    return std::find(kAudioExtensions.begin(), kAudioExtensions.end(), ext) != kAudioExtensions.end();
}

bool isPdfLowerExt(const std::string_view ext) {
    return ext == ".pdf";
}

bool isArchiveLowerExt(const std::string_view ext) {
    if (ext.empty()) return false;
    static constexpr std::array<std::string_view, 16> kArchiveExtensions = {
            ".zip", ".7z", ".rar", ".tar", ".gz", ".tgz", ".bz2", ".tbz2",
            ".xz", ".txz", ".zst", ".tzst", ".iso", ".cab", ".cpio", ".lz4",
    };
    return std::find(kArchiveExtensions.begin(), kArchiveExtensions.end(), ext) != kArchiveExtensions.end();
}

bool isTextLowerExt(const std::string_view ext) {
    if (ext.empty()) return false;
    static constexpr std::array<std::string_view, 24> kTextExtensions = {
            ".txt", ".md", ".markdown", ".json", ".xml", ".yaml", ".yml", ".toml",
            ".ini", ".cfg", ".conf", ".csv", ".tsv", ".log", ".c", ".h", ".cpp",
            ".hpp", ".py", ".js", ".ts", ".html", ".css", ".sh",
    };
    return std::find(kTextExtensions.begin(), kTextExtensions.end(), ext) != kTextExtensions.end();
}

}  // namespace

std::filesystem::path pathFromUtf8(const std::string_view utf8) {
    return std::filesystem::path(
            std::u8string_view(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}

std::string utf8FromPath(const std::filesystem::path& p) {
    const std::u8string u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::filesystem::path stripTrailingSeparators(const std::filesystem::path& input) {
    std::string raw = utf8FromPath(input);
    while (raw.size() > 1 && (raw.back() == '\\' || raw.back() == '/')) {
        // Keep drive roots like "C:\" intact.
        if (raw.size() == 3 && raw[1] == ':') break;
        raw.pop_back();
    }
    return pathFromUtf8(raw);
}

std::string formatBytes(const uint64_t bytes) {
    char buf[64];
    const double b = static_cast<double>(bytes);
    if (bytes >= 1024ull * 1024ull * 1024ull) {
        std::snprintf(buf, sizeof buf, "%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ull * 1024ull) {
        std::snprintf(buf, sizeof buf, "%.2f MB", b / (1024.0 * 1024.0));
    } else if (bytes >= 1024ull) {
        std::snprintf(buf, sizeof buf, "%.1f KB", b / 1024.0);
    } else {
        std::snprintf(buf, sizeof buf, "%llu bytes", static_cast<unsigned long long>(bytes));
    }
    return buf;
}

std::string asciiLower(const std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); i++) {
        const unsigned char ch = static_cast<unsigned char>(s[i]);
        out[i] = (ch >= 'A' && ch <= 'Z')
                ? static_cast<char>(ch + ('a' - 'A'))
                : static_cast<char>(ch);
    }
    return out;
}

std::string lowerExtensionUtf8(const std::filesystem::path& p) {
    return asciiLower(utf8FromPath(p.extension()));
}

char preferredPathSeparator() {
#ifdef _WIN32
    return '\\';
#else
    return '/';
#endif
}

std::string normalizeFilenameKey(const std::string_view nameUtf8) {
#ifdef _WIN32
    return asciiLower(nameUtf8);
#else
    return std::string(nameUtf8);
#endif
}

std::string normalizePathKey(const std::filesystem::path& p) {
    if (p.empty()) return {};
    const std::filesystem::path normalized = resolveFullPath(p).lexically_normal();
    std::string utf8 = utf8FromPath(normalized);
#ifdef _WIN32
    std::replace(utf8.begin(), utf8.end(), '/', '\\');
    utf8 = asciiLower(utf8);
#endif
    return utf8;
}

bool pathsEqual(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    return normalizePathKey(a) == normalizePathKey(b);
}

std::string cleanFolderPathString(std::string raw) {
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t' || raw.front() == '\r' || raw.front() == '\n')) {
        raw.erase(raw.begin());
    }
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' || raw.back() == '\n')) {
        raw.pop_back();
    }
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

std::string normalizeFolderKeyString(const std::string_view raw) {
    const std::string cleaned = cleanFolderPathString(std::string(raw));
    if (cleaned.empty()) return {};
    return normalizeFilenameKey(cleaned);
}

const std::vector<std::string_view>& supportedImageExtensions() {
    static const std::vector<std::string_view> kExtensions = {
            ".png", ".jpg", ".jpeg", ".jfif", ".webp", ".bmp", ".tga", ".gif",
            ".psd", ".hdr", ".pic", ".pnm", ".pgm", ".ppm",
    };
    return kExtensions;
}

bool isImagePath(const std::filesystem::path& p) {
    return isImageLowerExt(lowerExtensionUtf8(p));
}

bool isVideoPath(const std::filesystem::path& p) {
    return isVideoLowerExt(lowerExtensionUtf8(p));
}

bool isAudioPath(const std::filesystem::path& p) {
    return isAudioLowerExt(lowerExtensionUtf8(p));
}

bool isPdfPath(const std::filesystem::path& p) {
    return isPdfLowerExt(lowerExtensionUtf8(p));
}

bool isArchivePath(const std::filesystem::path& p) {
    return isArchiveLowerExt(lowerExtensionUtf8(p));
}

bool isTextPath(const std::filesystem::path& p) {
    return isTextLowerExt(lowerExtensionUtf8(p));
}

MediaKind classifyPath(const std::filesystem::path& p) {
    const std::string ext = lowerExtensionUtf8(p);
    if (ext.empty()) return MediaKind::Unknown;
    if (isImageLowerExt(ext)) return MediaKind::Image;
    if (isVideoLowerExt(ext)) return MediaKind::Video;
    if (isAudioLowerExt(ext)) return MediaKind::Audio;
    if (isPdfLowerExt(ext)) return MediaKind::Pdf;
    if (isArchiveLowerExt(ext)) return MediaKind::Archive;
    if (isTextLowerExt(ext)) return MediaKind::Text;
    return MediaKind::Unknown;
}

std::filesystem::path resolveFullPath(const std::filesystem::path& p) {
    std::error_code ec;
    std::filesystem::path full = std::filesystem::weakly_canonical(p, ec);
    if (!ec && !full.empty()) return full;
    ec.clear();
    full = std::filesystem::absolute(p, ec);
    if (!ec && !full.empty()) return full.lexically_normal();
    return p.lexically_normal();
}

std::filesystem::path resolveFullPathKeepLink(const std::filesystem::path& p) {
    if (p.empty()) return {};
    std::error_code ec;
    std::filesystem::path full = std::filesystem::absolute(p, ec);
    full = (ec || full.empty()) ? p.lexically_normal() : full.lexically_normal();
    if (full.filename().empty() && full.has_relative_path()) {
        full = full.parent_path();  // Drop a trailing slash: "link/" means the target, "link" the link.
    }
    if (!isLinkPath(full)) return resolveFullPath(p);
    return resolveFullPath(full.parent_path()) / full.filename();
}

bool isLinkPath(const std::filesystem::path& p) {
    std::error_code ec;
    const std::filesystem::file_type type = std::filesystem::symlink_status(p, ec).type();
#ifdef _MSC_VER
    if (type == std::filesystem::file_type::junction) return true;
#endif
    return type == std::filesystem::file_type::symlink;
}

bool pathEntryExists(const std::filesystem::path& p) {
    std::error_code ec;
    return std::filesystem::symlink_status(p, ec).type() != std::filesystem::file_type::not_found;
}

ReadFileStatus readTextFile(const std::filesystem::path& p, std::string& out) {
    out.clear();
    constexpr int kAttempts = 4;
    for (int attempt = 0; attempt < kAttempts; attempt++) {
        if (attempt > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        if (!pathEntryExists(p)) return ReadFileStatus::Missing;

        std::ifstream in(p, std::ios::binary);
        if (!in) continue;
        std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        if (in.bad()) continue;

        // A short read must not pass for the whole file.
        std::error_code ec;
        const auto size = std::filesystem::file_size(p, ec);
        if (ec || size != bytes.size()) continue;

        if (bytes.starts_with("\xEF\xBB\xBF")) {
            bytes.erase(0, 3);
        }
        out = std::move(bytes);
        return ReadFileStatus::Ok;
    }
    return ReadFileStatus::Failed;
}

std::filesystem::path makeUniqueTempPath(const std::filesystem::path& targetPath) {
    const uint32_t pid = platform::currentProcessId();
    const uint64_t nonce = gTempFileNonce.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path tmpPath = targetPath;
    tmpPath += "." + std::to_string(pid) + "." + std::to_string(nonce) + ".tmp";
    return tmpPath;
}

bool writeFileAtomic(const std::filesystem::path& targetPath, const std::string_view bytes) {
    std::filesystem::path tmpPath;
    try {
        if (targetPath.empty()) return false;

        std::error_code ec;
        const std::filesystem::path parent = targetPath.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) return false;
        }

        tmpPath = makeUniqueTempPath(targetPath);
        bool writeOk = false;
        {
            std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
            if (out) {
                if (!bytes.empty()) {
                    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                }
                out.flush();
                if (out) {
                    out.close();
                    writeOk = static_cast<bool>(out);
                }
            }
        }
        if (!writeOk) {
            std::error_code rmEc;
            std::filesystem::remove(tmpPath, rmEc);
            return false;
        }
        if (!platform::replaceFileAtomic(tmpPath, targetPath)) {
            std::error_code rmEc;
            std::filesystem::remove(tmpPath, rmEc);
            return false;
        }
        return true;
    } catch (...) {
        if (!tmpPath.empty()) {
            std::error_code rmEc;
            std::filesystem::remove(tmpPath, rmEc);
        }
        return false;
    }
}

}  // namespace file_utils
