#pragma once

#include <filesystem>
#include <vector>

struct ExplorerWindow;

// Handles long-running batch file operations (Move Favorites, Duplicate scan,
// Visual Similarity scan, Archive extraction, Zip compression) for an ExplorerWindow.
class BatchOpsController {
public:
    explicit BatchOpsController(ExplorerWindow& win) : win_(win) {}

    void moveFavorites();
    void checkForDuplicates();
    void checkForSimilarImages();
    void extractArchives(const std::vector<std::filesystem::path>& archives, int mode);
    void compressPathsToZip(const std::vector<std::filesystem::path>& sources);

private:
    ExplorerWindow& win_;
};
