#pragma once

#include "core/compressed_file.hpp"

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
