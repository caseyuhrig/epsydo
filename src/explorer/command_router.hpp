#pragma once

#include "explorer/app_types.hpp"
#include "explorer/explorer_context_menu.hpp"
#include "explorer/explorer_ui.hpp"

#include <filesystem>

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
    void handleExplorerDropdownAction(ExplorerMenuAction act);
    void handleExplorerAction(const ExplorerHitResult& hit, bool middleClick);
    void handleDroppedPath(const std::filesystem::path& droppedPath);
    void showContextMenu(int screenX, int screenY);
    void executeContextMenuAction(ExplorerContextAction act);

private:
    ExplorerWindow& win_;
};
