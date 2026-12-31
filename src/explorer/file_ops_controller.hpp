#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct ExplorerWindow;

// What a delete did. Items that were canceled before they started are not counted.
struct DeleteResult {
    std::vector<std::filesystem::path> deleted;
    size_t recycled = 0;
    size_t permanent = 0;
    size_t failed = 0;
    size_t keptNoRecycleBin = 0;  // Could not be recycled, and the user chose to keep them.
    bool cancelled = false;
};

// Handles single/multi-item file deletion (Recycle Bin / permanent) and inline rename
// workflows for an ExplorerWindow.
class FileOpsController {
public:
    explicit FileOpsController(ExplorerWindow& win) : win_(win) {}

    void deleteCurrentImage();
    // Asks first, explains any links, and offers to delete what they point to. Then deletes and shows the result.
    void confirmAndDelete(
            const std::vector<std::filesystem::path>& items,
            std::function<void(const DeleteResult&)> onComplete = nullptr);
    // Sends paths to the Recycle Bin without asking. Asks before deleting anything that can't go there for good.
    // Updates favorites, the folder index and the grid.
    void deletePaths(
            const std::vector<std::filesystem::path>& paths,
            const std::string& progressTitle,
            int showProgressAfterMs = 0,
            std::function<void(const DeleteResult&)> onComplete = nullptr);
    void showDeleteResult(
            const DeleteResult& result,
            const std::string& title,
            const std::string& singleName,  // Set to name the one deleted item instead of counting.
            const std::string& singular,
            const std::string& plural);
    void renameCurrentFile();

private:
    ExplorerWindow& win_;
};
