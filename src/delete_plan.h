#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

// What deleting a set of items means: which ones are links, and which real files and folders they point to.
// A link is a symlink, a junction or a Windows .lnk shortcut.
struct DeletePlan {
    std::vector<std::filesystem::path> items;  // What the user picked.
    size_t folders = 0;                        // How many items are real folders.
    size_t links = 0;                          // How many items are links.

    // The real files and folders behind those links. Each is listed once, and leaves out anything that is missing,
    // already covered by items, or not safe to delete through a link (see planDelete).
    std::vector<std::filesystem::path> sources;
    size_t sourceFolders = 0;

    std::filesystem::path linkTarget;  // Set when items is a single link and its target is known.
};

// Reads the links in `items`. Never offers a source that is a drive, part of Windows or an installed program,
// the user's home folder, or a folder that holds one of the items.
DeletePlan planDelete(const std::vector<std::filesystem::path>& items);

// The items, followed by the link sources when includeSources is set.
std::vector<std::filesystem::path> pathsToDelete(const DeletePlan& plan, bool includeSources);

struct DeletePrompt {
    std::string title;
    std::string message;
    std::string checkboxLabel;  // Empty when there are no link sources to offer.
};

DeletePrompt describeDelete(const DeletePlan& plan);

// "1 item", "3 items".
std::string countText(size_t count, const std::string& singular, const std::string& plural);
