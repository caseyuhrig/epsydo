#include "core/libarchive_file.hpp"

#include "core/file_utils.hpp"
#include "platform/platform.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <fstream>
#include <vector>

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

    std::vector<ArchiveSourceEntry> entries;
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
        const ArchiveSourceEntry& e = entries[i];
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
