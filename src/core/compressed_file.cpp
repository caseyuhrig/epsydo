#include "core/compressed_file.hpp"

#include "core/file_utils.hpp"
#include "core/libarchive_file.hpp"
#include "core/zip_file.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <string_view>

namespace {

std::filesystem::path pathFromUtf8Segment(const std::string& utf8) {
    return std::filesystem::path(std::u8string(
            reinterpret_cast<const char8_t*>(utf8.data()),
            reinterpret_cast<const char8_t*>(utf8.data() + utf8.size())));
}

}  // namespace

void CompressedFile::collectSourceEntries(
        const std::vector<std::filesystem::path>& sources,
        const ArchiveProgressCallbacks& cb,
        std::vector<ArchiveSourceEntry>& out) {
    for (const std::filesystem::path& rawSrc : sources) {
        if (cb.isCancelled()) return;
        std::error_code ec;
        if (!std::filesystem::exists(rawSrc, ec) || ec) continue;
        const std::string rootName = file_utils::utf8FromPath(rawSrc.filename());
        if (rootName.empty()) continue;

        const bool isDir = std::filesystem::is_directory(rawSrc, ec) && !ec;
        if (!isDir) {
            out.push_back({rawSrc, rootName, false});
            continue;
        }

        out.push_back({rawSrc, rootName + "/", true});
        std::filesystem::recursive_directory_iterator it(
                rawSrc, std::filesystem::directory_options::skip_permission_denied, ec);
        const std::filesystem::recursive_directory_iterator end;
        while (!ec && it != end) {
            if (cb.isCancelled()) return;
            const std::filesystem::path p = it->path();
            std::error_code relEc;
            const std::filesystem::path rel = std::filesystem::relative(p, rawSrc, relEc);
            if (!relEc && !rel.empty()) {
                std::string relUtf8 = file_utils::utf8FromPath(rel);
                std::replace(relUtf8.begin(), relUtf8.end(), '\\', '/');
                std::error_code typeEc;
                const bool childDir = it->is_directory(typeEc) && !typeEc;
                out.push_back({p, rootName + "/" + relUtf8 + (childDir ? "/" : ""), childDir});
            }
            it.increment(ec);
        }
    }
}

bool CompressedFile::isSupportedArchive(const std::filesystem::path& path) {
    return file_utils::isArchivePath(path);
}

bool CompressedFile::isZipFile(const std::filesystem::path& path) {
    return file_utils::lowerExtensionUtf8(path) == ".zip";
}

std::string CompressedFile::defaultExtractFolderName(const std::filesystem::path& archivePath) {
    std::string filename = file_utils::utf8FromPath(archivePath.filename());
    std::string lower = file_utils::asciiLower(filename);

    static constexpr std::array<std::string_view, 5> kCompoundExts = {
            ".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lz4",
    };
    for (const std::string_view ext : kCompoundExts) {
        if (lower.size() > ext.size() &&
            lower.compare(lower.size() - ext.size(), ext.size(), ext) == 0) {
            return filename.substr(0, filename.size() - ext.size());
        }
    }

    std::string stem = file_utils::utf8FromPath(archivePath.stem());
    return stem.empty() ? std::string("Extracted") : stem;
}

std::filesystem::path CompressedFile::uniqueOutputPath(
        const std::filesystem::path& dir,
        const std::string& baseName,
        const std::string& extension) {
    const std::string cleanBase = baseName.empty() ? "Archive" : baseName;
    std::filesystem::path candidate = dir / pathFromUtf8Segment(cleanBase + extension);
    std::error_code ec;
    if (!std::filesystem::exists(candidate, ec) && !ec) {
        return candidate;
    }
    for (int i = 1; i < 100000; i++) {
        candidate = dir / pathFromUtf8Segment(cleanBase + " (" + std::to_string(i) + ")" + extension);
        ec.clear();
        if (!std::filesystem::exists(candidate, ec) && !ec) {
            return candidate;
        }
    }
    return dir / pathFromUtf8Segment(cleanBase + "_new" + extension);
}

std::optional<std::filesystem::path> CompressedFile::safeResolveEntryPath(
        const std::filesystem::path& destRoot,
        const std::string& rawEntryName) {
    if (destRoot.empty() || rawEntryName.empty()) return std::nullopt;

    if (rawEntryName.find('\0') != std::string::npos) return std::nullopt;
    if (rawEntryName.front() == '/' || rawEntryName.front() == '\\') return std::nullopt;
    if (rawEntryName.size() >= 2 &&
        std::isalpha(static_cast<unsigned char>(rawEntryName[0])) && rawEntryName[1] == ':') {
        return std::nullopt;
    }

    std::filesystem::path result = destRoot;
    size_t pos = 0;
    bool hasComponent = false;
    while (pos < rawEntryName.size()) {
        size_t sep = rawEntryName.find_first_of("/\\", pos);
        const std::string part = (sep == std::string::npos)
                ? rawEntryName.substr(pos)
                : rawEntryName.substr(pos, sep - pos);
        pos = (sep == std::string::npos) ? rawEntryName.size() : (sep + 1u);

        if (part.empty() || part == ".") continue;
        if (part == "..") return std::nullopt;
        if (part.find(':') != std::string::npos) return std::nullopt;

        result /= pathFromUtf8Segment(part);
        hasComponent = true;
    }
    if (!hasComponent) return std::nullopt;
    return result;
}

std::unique_ptr<CompressedFile> CompressedFile::open(const std::filesystem::path& path) {
    if (isZipFile(path)) {
        return std::make_unique<ZipFile>(path);
    }
    return std::make_unique<LibArchiveFile>(path);
}
