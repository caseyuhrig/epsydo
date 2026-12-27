#pragma once

#include <cstddef>
#include <filesystem>
#include <unordered_set>
#include <vector>

// Which items are selected in a list, following the usual Windows click rules.
// Items are remembered by path, so sorting or refreshing the list can't move the selection onto other files.
class ItemSelection {
public:
    using Path = std::filesystem::path;

    bool empty() const { return selected_.empty(); }
    size_t size() const { return selected_.size(); }
    bool contains(const Path& item) const { return selected_.count(item.native()) > 0; }

    void clear();

    // Plain click: select this item and nothing else.
    void selectOnly(const Path& item);

    // Ctrl+click: add or remove this item and leave the rest alone.
    void toggle(const Path& item);

    // Shift+click: select everything from the last clicked item to items[to].
    // keepOthers (Ctrl+Shift+click) adds that range to what is already selected.
    void selectRange(const std::vector<Path>& items, size_t to, bool keepOthers);

    // Ctrl+A.
    void selectAll(const std::vector<Path>& items);

    // Drops anything that is no longer in the list, so a hidden or deleted item is never acted on.
    void keepOnly(const std::vector<Path>& items);

    // The selected items, in list order.
    std::vector<Path> inOrder(const std::vector<Path>& items) const;

private:
    std::unordered_set<Path::string_type> selected_;
    Path anchor_;  // Where a Shift+click range starts.
};
