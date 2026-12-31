#include "core/zip_file.hpp"

#include "core/file_utils.hpp"
#include "platform/platform.hpp"

#include <zip.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <vector>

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
        const ArchiveSourceEntry& e = entries[i];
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
