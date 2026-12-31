#pragma once

#include "explorer/explorer_types.hpp"
#include "platform/platform.hpp"
#include "ui/ui_runtime.hpp"

#include <filesystem>
#include <string>
#include <vector>

// Owns the shared OS shell namespace tree template and resolves sidebar/folder icons
// into the reusable UiRuntime icon atlas.
class ShellNavStore {
public:
    std::vector<NavTreeItem> templateRoots;
    bool initialized = false;
    int defaultFolderIconLayer = -1;

    static std::string navIconKey(const platform::NavNode& node);

    int findNavIconLayer(const UiRuntime& ui, const platform::NavNode& node) const;
    int getOrLoadNavIconLayer(UiRuntime& ui, const platform::NavNode& node);
    int getOrLoadFolderIconLayer(UiRuntime& ui, const std::filesystem::path& dir);

    void ensureLoaded(UiRuntime& ui);

    static bool erasePinnedNode(std::vector<NavTreeItem>& items, const platform::NavNode& target);
};
