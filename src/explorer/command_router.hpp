#pragma once

#include "explorer/explorer_types.hpp"
#include "explorer/explorer_context_menu.hpp"

#include <filesystem>
#include <vector>

struct ExplorerWindow;

// Routes deferred WindowCommands, shared keyboard shortcuts, Explorer toolbar/dropdown/nav
// actions, drag-and-drop paths, and Vulkan context-menu actions for an ExplorerWindow.
class CommandRouter {
public:
    explicit CommandRouter(ExplorerWindow& win) : win_(win) {}

    void enqueue(WindowCommand cmd);
    void enqueue(const WindowCommandKind kind) { enqueue(WindowCommand::simple(kind)); }
    void processPending();
    bool handleSharedViewKey(int key, int action, int mods);
    std::vector<UiToolbarButtonSpec> buildToolbarSpecs() const;
    std::vector<UiDropdownItem> buildDropdownItems() const;
    void handleExplorerDropdownAction(ExplorerMenuAction act);
    void handleToolbarAction(ExplorerToolbarAction act);
    void handleNavTreeAction(uint64_t nodeId, bool toggleOnly, bool middleClick);
    void handleDroppedPath(const std::filesystem::path& droppedPath);
    void showContextMenu(int screenX, int screenY);
    void executeContextMenuAction(ExplorerContextAction act);

private:
    ExplorerWindow& win_;
};
