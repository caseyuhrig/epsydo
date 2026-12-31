#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

struct ArchiveProgressCallbacks {
    const std::atomic<bool>* cancelRequested = nullptr;
    // Called on the worker thread with (completedUnits, totalUnits, currentEntryName).
    // totalUnits may be 0 when total entry count is unknown ahead of time (streaming formats).
    std::function<void(size_t completed, size_t total, const std::string& currentEntry)> onProgress;

    bool isCancelled() const {
        return cancelRequested != nullptr && cancelRequested->load(std::memory_order_relaxed);
    }
};

// Base class representing a compressed archive file on disk.
// Concrete subclasses implement format-specific libraries directly:
//   - ZipFile        (libzip: .zip creation and extraction)
//   - LibArchiveFile (libarchive: .7z, .rar/.rar5, .tar.*, .gz, .bz2, .xz, .zst, .iso, .cab, ...)
class CompressedFile {
public:
    explicit CompressedFile(std::filesystem::path archivePath)
            : path_(std::move(archivePath)) {}
    virtual ~CompressedFile() = default;

    CompressedFile(const CompressedFile&) = delete;
    CompressedFile& operator=(const CompressedFile&) = delete;

    const std::filesystem::path& path() const { return path_; }

    static bool isSupportedArchive(const std::filesystem::path& path);
    static bool isZipFile(const std::filesystem::path& path);

    // Returns the clean folder name for "Extract to <name>/" (strips compound suffixes like .tar.gz).
    static std::string defaultExtractFolderName(const std::filesystem::path& archivePath);

    // Picks a collision-free output path inside dir (e.g. "Photos.zip", "Photos (1).zip", ...).
    static std::filesystem::path uniqueOutputPath(
            const std::filesystem::path& dir,
            const std::string& baseName,
            const std::string& extension);

    // Zip-Slip / path-traversal guard: resolves a relative archive entry name strictly inside
    // destRoot, returning std::nullopt if the entry attempts to escape or use absolute/drive paths.
    static std::optional<std::filesystem::path> safeResolveEntryPath(
            const std::filesystem::path& destRoot,
            const std::string& rawEntryName);

    // Opens the appropriate subclass for path (ZipFile for .zip, LibArchiveFile for all other archives).
    static std::unique_ptr<CompressedFile> open(const std::filesystem::path& path);

    virtual const char* backendName() const = 0;

    // Extracts all entries from this archive into destDir. Returns false on failure or cancellation.
    virtual bool extractTo(
            const std::filesystem::path& destDir,
            const ArchiveProgressCallbacks& cb,
            std::string& errorOut) = 0;

    // Compresses the given source files/folders into this archive path atomically.
    virtual bool compress(
            const std::vector<std::filesystem::path>& sources,
            const ArchiveProgressCallbacks& cb,
            std::string& errorOut) = 0;

protected:
    std::filesystem::path path_;
};

// .zip archive implementation powered directly by libzip.
class ZipFile final : public CompressedFile {
public:
    explicit ZipFile(std::filesystem::path archivePath)
            : CompressedFile(std::move(archivePath)) {}

    const char* backendName() const override { return "libzip"; }

    bool extractTo(
            const std::filesystem::path& destDir,
            const ArchiveProgressCallbacks& cb,
            std::string& errorOut) override;

    bool compress(
            const std::vector<std::filesystem::path>& sources,
            const ArchiveProgressCallbacks& cb,
            std::string& errorOut) override;
};

// Multi-format archive implementation powered directly by libarchive
// (.7z, .rar, .tar, .tar.gz/.tgz, .tar.bz2/.tbz2, .tar.xz/.txz, .tar.zst, .iso, .cab, .cpio, ...).
class LibArchiveFile final : public CompressedFile {
public:
    explicit LibArchiveFile(std::filesystem::path archivePath)
            : CompressedFile(std::move(archivePath)) {}

    const char* backendName() const override { return "libarchive"; }

    bool extractTo(
            const std::filesystem::path& destDir,
            const ArchiveProgressCallbacks& cb,
            std::string& errorOut) override;

    bool compress(
            const std::vector<std::filesystem::path>& sources,
            const ArchiveProgressCallbacks& cb,
            std::string& errorOut) override;
};
