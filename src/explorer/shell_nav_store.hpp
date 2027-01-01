#pragma once

#include "explorer/explorer_types.hpp"
#include "gfx/filament_runtime.hpp"
#include "platform/platform.hpp"

#include <filesystem>
#include <string>
#include <vector>

// Owns the shared OS shell namespace tree template and resolves sidebar/folder icons
// into the reusable FilamentRuntime icon atlas.
class ShellNavStore {
public:
    std::vector<NavTreeItem> templateRoots;
    bool initialized = false;
    int defaultFolderIconLayer = -1;

    static std::string navIconKey(const platform::NavNode& node);

    int findNavIconLayer(const FilamentRuntime& gfx, const platform::NavNode& node) const;
    int getOrLoadNavIconLayer(FilamentRuntime& gfx, const platform::NavNode& node);
    int getOrLoadFolderIconLayer(FilamentRuntime& gfx, const std::filesystem::path& dir);
    int getOrLoadPathIconLayer(FilamentRuntime& gfx, const std::filesystem::path& path, bool isDirectory);

    void ensureLoaded(FilamentRuntime& gfx);

    static bool erasePinnedNode(std::vector<NavTreeItem>& items, const platform::NavNode& target);
};
