#include "compressed_file.h"

#include "file_utils.h"
#include "platform.h"

#include <archive.h>
#include <archive_entry.h>
#include <zip.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <string_view>
#include <utility>

namespace {

struct SourceEntry {
    std::filesystem::path diskPath;
    std::string archiveName;  // Forward-slash relative path inside the archive
    bool isDirectory = false;
};

void collectSourceEntries(
        const std::vector<std::filesystem::path>& sources,
        const ArchiveProgressCallbacks& cb,
        std::vector<SourceEntry>& out) {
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

std::filesystem::path pathFromUtf8Segment(const std::string& utf8) {
    return std::filesystem::path(std::u8string(
            reinterpret_cast<const char8_t*>(utf8.data()),
            reinterpret_cast<const char8_t*>(utf8.data() + utf8.size())));
}

}  // namespace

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

    // Reject NUL bytes, leading slashes/backslashes, or Windows drive-letter prefixes ("C:...").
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

// =============================================================================
// ZipFile (libzip)
// =============================================================================

bool ZipFile::extractTo(
        const std::filesystem::path& destDir,
        const ArchiveProgressCallbacks& cb,
        std::string& errorOut) {
    errorOut.clear();
    if (path_.empty() || destDir.empty()) {
        errorOut = "Invalid archive or destination path.";
        return false;
    }

    std::error_code dirEc;
    std::filesystem::create_directories(destDir, dirEc);
    if (dirEc) {
        errorOut = "Could not create destination folder: " + dirEc.message();
        return false;
    }

    const std::string utf8Archive = file_utils::utf8FromPath(path_);
    int zipErr = 0;
    zip_t* za = zip_open(utf8Archive.c_str(), ZIP_RDONLY, &zipErr);
    if (za == nullptr) {
        zip_error_t ze;
        zip_error_init_with_code(&ze, zipErr);
        errorOut = std::string("Could not open zip archive: ") + zip_error_strerror(&ze);
        zip_error_fini(&ze);
        return false;
    }

    struct ZipCloser {
        zip_t* z = nullptr;
        ~ZipCloser() { if (z != nullptr) zip_close(z); }
    } closer{za};

    const zip_int64_t numEntries = zip_get_num_entries(za, 0);
    if (numEntries < 0) {
        errorOut = "Could not inspect zip archive entries.";
        return false;
    }
    const size_t total = static_cast<size_t>(numEntries);
    std::vector<char> buf(65536);

    for (zip_uint64_t i = 0; i < static_cast<zip_uint64_t>(numEntries); i++) {
        if (cb.isCancelled()) {
            errorOut = "Canceled.";
            return false;
        }
        zip_stat_t st{};
        if (zip_stat_index(za, i, 0, &st) != 0 || st.name == nullptr) {
            continue;
        }
        const std::string entryName(st.name);
        if (cb.onProgress) {
            cb.onProgress(static_cast<size_t>(i), total, entryName);
        }

        const bool isDir = !entryName.empty() &&
                (entryName.back() == '/' || entryName.back() == '\\');
        const auto targetOpt = safeResolveEntryPath(destDir, entryName);
        if (!targetOpt.has_value()) {
            errorOut = "Skipped unsafe archive entry: " + entryName;
            return false;
        }

        const std::filesystem::path& outPath = *targetOpt;
        if (isDir) {
            std::error_code ec;
            std::filesystem::create_directories(outPath, ec);
            continue;
        }

        std::error_code ec;
        const std::filesystem::path parent = outPath.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                errorOut = "Could not create folder for " + entryName + ": " + ec.message();
                return false;
            }
        }

        zip_file_t* zf = zip_fopen_index(za, i, 0);
        if (zf == nullptr) {
            errorOut = std::string("Could not read zip entry \"") + entryName + "\": " + zip_strerror(za);
            return false;
        }
        struct EntryCloser {
            zip_file_t* f = nullptr;
            ~EntryCloser() { if (f != nullptr) zip_fclose(f); }
        } entryCloser{zf};

        std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            errorOut = "Could not create file: " + file_utils::utf8FromPath(outPath);
            return false;
        }

        for (;;) {
            if (cb.isCancelled()) {
                out.close();
                std::filesystem::remove(outPath, ec);
                errorOut = "Canceled.";
                return false;
            }
            const zip_int64_t n = zip_fread(zf, buf.data(), buf.size());
            if (n < 0) {
                out.close();
                std::filesystem::remove(outPath, ec);
                errorOut = "Failed decompressing \"" + entryName + "\": " + zip_file_strerror(zf);
                return false;
            }
            if (n == 0) break;
            out.write(buf.data(), static_cast<std::streamsize>(n));
            if (!out) {
                out.close();
                std::filesystem::remove(outPath, ec);
                errorOut = "Disk write failed for " + entryName;
                return false;
            }
        }
    }

    if (cb.onProgress) {
        cb.onProgress(total, total, {});
    }
    return true;
}

bool ZipFile::compress(
        const std::vector<std::filesystem::path>& sources,
        const ArchiveProgressCallbacks& cb,
        std::string& errorOut) {
    errorOut.clear();
    if (path_.empty() || sources.empty()) {
        errorOut = "No items specified to compress.";
        return false;
    }

    std::vector<SourceEntry> entries;
    collectSourceEntries(sources, cb, entries);
    if (cb.isCancelled()) {
        errorOut = "Canceled.";
        return false;
    }
    if (entries.empty()) {
        errorOut = "No readable files found to compress.";
        return false;
    }

    std::error_code dirEc;
    if (!path_.parent_path().empty()) {
        std::filesystem::create_directories(path_.parent_path(), dirEc);
        if (dirEc) {
            errorOut = "Could not create output folder: " + dirEc.message();
            return false;
        }
    }

    const std::filesystem::path tmpPath = file_utils::makeUniqueTempPath(path_);
    const std::string utf8Tmp = file_utils::utf8FromPath(tmpPath);

    int zipErr = 0;
    zip_t* za = zip_open(utf8Tmp.c_str(), ZIP_CREATE | ZIP_TRUNCATE, &zipErr);
    if (za == nullptr) {
        zip_error_t ze;
        zip_error_init_with_code(&ze, zipErr);
        errorOut = std::string("Could not create zip archive: ") + zip_error_strerror(&ze);
        zip_error_fini(&ze);
        return false;
    }

    auto cleanupDiscard = [&]() {
        if (za != nullptr) {
            zip_discard(za);
            za = nullptr;
        }
        std::error_code rmEc;
        std::filesystem::remove(tmpPath, rmEc);
    };

    const size_t total = entries.size();
    for (size_t i = 0; i < total; i++) {
        if (cb.isCancelled()) {
            cleanupDiscard();
            errorOut = "Canceled.";
            return false;
        }
        const SourceEntry& e = entries[i];
        if (e.isDirectory) {
            if (zip_dir_add(za, e.archiveName.c_str(), ZIP_FL_ENC_UTF_8) < 0) {
                errorOut = std::string("Failed adding folder \"") + e.archiveName + "\": " + zip_strerror(za);
                cleanupDiscard();
                return false;
            }
        } else {
#ifdef _WIN32
            zip_source_t* src = zip_source_win32w(za, e.diskPath.c_str(), 0, -1);
#else
            const std::string utf8Disk = file_utils::utf8FromPath(e.diskPath);
            zip_source_t* src = zip_source_file(za, utf8Disk.c_str(), 0, -1);
#endif
            if (src == nullptr) {
                errorOut = std::string("Could not open \"") + e.archiveName + "\": " + zip_strerror(za);
                cleanupDiscard();
                return false;
            }
            if (zip_file_add(za, e.archiveName.c_str(), src, ZIP_FL_ENC_UTF_8 | ZIP_FL_OVERWRITE) < 0) {
                zip_source_free(src);
                errorOut = std::string("Failed adding \"") + e.archiveName + "\": " + zip_strerror(za);
                cleanupDiscard();
                return false;
            }
        }
    }

    struct ProgressState {
        const ArchiveProgressCallbacks* cb = nullptr;
        size_t total = 1;
        std::string label;
    };
    ProgressState pstate{&cb, std::max<size_t>(1, total), file_utils::utf8FromPath(path_.filename())};

    zip_register_progress_callback_with_state(
            za,
            0.01,
            [](zip_t*, const double progress, void* ud) {
                auto* st = static_cast<ProgressState*>(ud);
                if (st != nullptr && st->cb != nullptr && st->cb->onProgress) {
                    const size_t done = static_cast<size_t>(
                            std::clamp(std::lround(progress * static_cast<double>(st->total)),
                                    0L, static_cast<long>(st->total)));
                    st->cb->onProgress(done, st->total, st->label);
                }
            },
            nullptr,
            &pstate);

    zip_register_cancel_callback_with_state(
            za,
            [](zip_t*, void* ud) -> int {
                auto* st = static_cast<ProgressState*>(ud);
                return (st != nullptr && st->cb != nullptr && st->cb->isCancelled()) ? 1 : 0;
            },
            nullptr,
            &pstate);

    if (zip_close(za) != 0) {
        const std::string err = zip_strerror(za);
        cleanupDiscard();
        errorOut = cb.isCancelled() ? "Canceled." : ("Failed finalizing zip archive: " + err);
        return false;
    }
    za = nullptr;

    if (!platform::replaceFileAtomic(tmpPath, path_)) {
        std::error_code rmEc;
        std::filesystem::remove(tmpPath, rmEc);
        errorOut = "Could not move completed zip archive into place.";
        return false;
    }
    if (cb.onProgress) {
        cb.onProgress(total, total, {});
    }
    return true;
}

// =============================================================================
// LibArchiveFile (libarchive)
// =============================================================================

bool LibArchiveFile::extractTo(
        const std::filesystem::path& destDir,
        const ArchiveProgressCallbacks& cb,
        std::string& errorOut) {
    errorOut.clear();
    if (path_.empty() || destDir.empty()) {
        errorOut = "Invalid archive or destination path.";
        return false;
    }

    std::error_code dirEc;
    std::filesystem::create_directories(destDir, dirEc);
    if (dirEc) {
        errorOut = "Could not create destination folder: " + dirEc.message();
        return false;
    }

    archive* a = archive_read_new();
    if (a == nullptr) {
        errorOut = "Could not initialize archive reader.";
        return false;
    }
    struct ArchiveReadCloser {
        archive* ptr = nullptr;
        ~ArchiveReadCloser() { if (ptr != nullptr) archive_read_free(ptr); }
    } closer{a};

    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    archive_read_support_format_raw(a);

#ifdef _WIN32
    const int openRes = archive_read_open_filename_w(a, path_.c_str(), 65536);
#else
    const std::string utf8Path = file_utils::utf8FromPath(path_);
    const int openRes = archive_read_open_filename(a, utf8Path.c_str(), 65536);
#endif
    if (openRes != ARCHIVE_OK) {
        const char* msg = archive_error_string(a);
        errorOut = std::string("Could not open archive: ") + (msg ? msg : "unsupported format");
        return false;
    }

    archive_entry* entry = nullptr;
    size_t extractedCount = 0;
    std::vector<char> buf(65536);

    for (;;) {
        if (cb.isCancelled()) {
            errorOut = "Canceled.";
            return false;
        }
        const int r = archive_read_next_header(a, &entry);
        if (r == ARCHIVE_EOF) break;
        if (r != ARCHIVE_OK && r != ARCHIVE_WARN) {
            const char* msg = archive_error_string(a);
            errorOut = std::string("Error reading archive: ") + (msg ? msg : "corrupt archive");
            return false;
        }

        std::string entryName;
        if (const char* u8 = archive_entry_pathname_utf8(entry); u8 != nullptr && *u8 != '\0') {
            entryName = u8;
        } else if (const char* raw = archive_entry_pathname(entry); raw != nullptr && *raw != '\0') {
            entryName = raw;
        }
        // Raw single-file streams (e.g. standalone .gz / .xz / .zst) report pathname "data".
        if (archive_format(a) == ARCHIVE_FORMAT_RAW && (entryName.empty() || entryName == "data")) {
            entryName = defaultExtractFolderName(path_);
        }
        if (entryName.empty()) continue;

        if (cb.onProgress) {
            cb.onProgress(extractedCount, 0, entryName);
        }

        const auto targetOpt = safeResolveEntryPath(destDir, entryName);
        if (!targetOpt.has_value()) {
            errorOut = "Skipped unsafe archive entry: " + entryName;
            return false;
        }
        const std::filesystem::path& outPath = *targetOpt;

        const auto fileType = archive_entry_filetype(entry);
        if (fileType == AE_IFDIR) {
            std::error_code ec;
            std::filesystem::create_directories(outPath, ec);
            extractedCount++;
            continue;
        }
        if (fileType != AE_IFREG && fileType != 0) {
            // Skip symlinks / device nodes / FIFOs inside untrusted archives for data safety.
            archive_read_data_skip(a);
            extractedCount++;
            continue;
        }

        std::error_code ec;
        const std::filesystem::path parent = outPath.parent_path();
        if (!parent.empty()) {
            std::filesystem::create_directories(parent, ec);
            if (ec) {
                errorOut = "Could not create folder for " + entryName + ": " + ec.message();
                return false;
            }
        }

        std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
        if (!out) {
            errorOut = "Could not create file: " + file_utils::utf8FromPath(outPath);
            return false;
        }

        for (;;) {
            if (cb.isCancelled()) {
                out.close();
                std::filesystem::remove(outPath, ec);
                errorOut = "Canceled.";
                return false;
            }
            const la_ssize_t n = archive_read_data(a, buf.data(), buf.size());
            if (n < 0) {
                out.close();
                std::filesystem::remove(outPath, ec);
                const char* msg = archive_error_string(a);
                errorOut = std::string("Failed extracting \"") + entryName + "\": " + (msg ? msg : "read error");
                return false;
            }
            if (n == 0) break;
            out.write(buf.data(), static_cast<std::streamsize>(n));
            if (!out) {
                out.close();
                std::filesystem::remove(outPath, ec);
                errorOut = "Disk write failed for " + entryName;
                return false;
            }
        }
        extractedCount++;
    }

    if (cb.onProgress) {
        cb.onProgress(extractedCount, extractedCount, {});
    }
    return true;
}

bool LibArchiveFile::compress(
        const std::vector<std::filesystem::path>& sources,
        const ArchiveProgressCallbacks& cb,
        std::string& errorOut) {
    errorOut.clear();
    if (path_.empty() || sources.empty()) {
        errorOut = "No items specified to compress.";
        return false;
    }

    std::vector<SourceEntry> entries;
    collectSourceEntries(sources, cb, entries);
    if (cb.isCancelled()) {
        errorOut = "Canceled.";
        return false;
    }
    if (entries.empty()) {
        errorOut = "No readable files found to compress.";
        return false;
    }

    archive* a = archive_write_new();
    if (a == nullptr) {
        errorOut = "Could not initialize archive writer.";
        return false;
    }
    struct ArchiveWriteCloser {
        archive* ptr = nullptr;
        ~ArchiveWriteCloser() { if (ptr != nullptr) archive_write_free(ptr); }
    } closer{a};

    const std::string ext = file_utils::lowerExtensionUtf8(path_);
    if (ext == ".7z") {
        archive_write_set_format_7zip(a);
    } else if (ext == ".tar") {
        archive_write_set_format_pax_restricted(a);
    } else if (ext == ".gz" || ext == ".tgz") {
        archive_write_set_format_pax_restricted(a);
        archive_write_add_filter_gzip(a);
    } else if (ext == ".bz2" || ext == ".tbz2") {
        archive_write_set_format_pax_restricted(a);
        archive_write_add_filter_bzip2(a);
    } else if (ext == ".xz" || ext == ".txz") {
        archive_write_set_format_pax_restricted(a);
        archive_write_add_filter_xz(a);
    } else if (ext == ".zst" || ext == ".tzst") {
        archive_write_set_format_pax_restricted(a);
        archive_write_add_filter_zstd(a);
    } else {
        archive_write_set_format_zip(a);
    }

    const std::filesystem::path tmpPath = file_utils::makeUniqueTempPath(path_);
#ifdef _WIN32
    const int openRes = archive_write_open_filename_w(a, tmpPath.c_str());
#else
    const std::string utf8Tmp = file_utils::utf8FromPath(tmpPath);
    const int openRes = archive_write_open_filename(a, utf8Tmp.c_str());
#endif
    if (openRes != ARCHIVE_OK) {
        const char* msg = archive_error_string(a);
        errorOut = std::string("Could not create archive: ") + (msg ? msg : "open failed");
        return false;
    }

    std::vector<char> buf(65536);
    const size_t total = entries.size();
    for (size_t i = 0; i < total; i++) {
        if (cb.isCancelled()) {
            archive_write_close(a);
            std::error_code rmEc;
            std::filesystem::remove(tmpPath, rmEc);
            errorOut = "Canceled.";
            return false;
        }
        const SourceEntry& e = entries[i];
        if (cb.onProgress) {
            cb.onProgress(i, total, e.archiveName);
        }

        archive_entry* ae = archive_entry_new();
        archive_entry_set_pathname_utf8(ae, e.archiveName.c_str());
        if (e.isDirectory) {
            archive_entry_set_filetype(ae, AE_IFDIR);
            archive_entry_set_perm(ae, 0755);
            archive_entry_set_size(ae, 0);
            archive_write_header(a, ae);
            archive_entry_free(ae);
            continue;
        }

        std::error_code szEc;
        const uintmax_t fsize = std::filesystem::file_size(e.diskPath, szEc);
        archive_entry_set_filetype(ae, AE_IFREG);
        archive_entry_set_perm(ae, 0644);
        archive_entry_set_size(ae, szEc ? 0 : static_cast<la_int64_t>(fsize));
        if (archive_write_header(a, ae) != ARCHIVE_OK) {
            const char* msg = archive_error_string(a);
            archive_entry_free(ae);
            archive_write_close(a);
            std::error_code rmEc;
            std::filesystem::remove(tmpPath, rmEc);
            errorOut = std::string("Failed writing header for ") + e.archiveName + ": " + (msg ? msg : "error");
            return false;
        }
        archive_entry_free(ae);

        std::ifstream in(e.diskPath, std::ios::binary);
        while (in) {
            if (cb.isCancelled()) {
                in.close();
                archive_write_close(a);
                std::error_code rmEc;
                std::filesystem::remove(tmpPath, rmEc);
                errorOut = "Canceled.";
                return false;
            }
            in.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const std::streamsize got = in.gcount();
            if (got > 0 && archive_write_data(a, buf.data(), static_cast<size_t>(got)) < 0) {
                const char* msg = archive_error_string(a);
                in.close();
                archive_write_close(a);
                std::error_code rmEc;
                std::filesystem::remove(tmpPath, rmEc);
                errorOut = std::string("Failed compressing ") + e.archiveName + ": " + (msg ? msg : "error");
                return false;
            }
        }
    }

    if (archive_write_close(a) != ARCHIVE_OK) {
        const char* msg = archive_error_string(a);
        std::error_code rmEc;
        std::filesystem::remove(tmpPath, rmEc);
        errorOut = std::string("Failed closing archive: ") + (msg ? msg : "error");
        return false;
    }
    if (!platform::replaceFileAtomic(tmpPath, path_)) {
        std::error_code rmEc;
        std::filesystem::remove(tmpPath, rmEc);
        errorOut = "Could not move completed archive into place.";
        return false;
    }
    if (cb.onProgress) {
        cb.onProgress(total, total, {});
    }
    return true;
}
