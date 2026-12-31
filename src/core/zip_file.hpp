#pragma once

#include "core/compressed_file.hpp"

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
