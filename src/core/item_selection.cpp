#include "core/item_selection.hpp"

#include <algorithm>
#include <utility>

void ItemSelection::clear() {
    selected_.clear();
    anchor_.clear();
}

void ItemSelection::selectOnly(const Path& item) {
    selected_.clear();
    selected_.insert(item.native());
    anchor_ = item;
}

void ItemSelection::toggle(const Path& item) {
    if (selected_.erase(item.native()) == 0) selected_.insert(item.native());
    anchor_ = item;
}

void ItemSelection::selectRange(const std::vector<Path>& items, const size_t to, const bool keepOthers) {
    if (to >= items.size()) return;
    const auto anchorIt = std::find(items.begin(), items.end(), anchor_);
    if (anchorIt == items.end()) anchor_ = items[to];
    const size_t from = (anchorIt == items.end()) ? to : static_cast<size_t>(anchorIt - items.begin());

    if (!keepOthers) selected_.clear();
    for (size_t i = std::min(from, to); i <= std::max(from, to); i++) {
        selected_.insert(items[i].native());
    }
}

void ItemSelection::selectAll(const std::vector<Path>& items) {
    for (const Path& item : items) selected_.insert(item.native());
}

void ItemSelection::keepOnly(const std::vector<Path>& items) {
    if (selected_.empty()) return;
    std::unordered_set<Path::string_type> kept;
    for (const Path& item : items) {
        if (contains(item)) kept.insert(item.native());
    }
    selected_ = std::move(kept);
}

std::vector<ItemSelection::Path> ItemSelection::inOrder(const std::vector<Path>& items) const {
    std::vector<Path> out;
    out.reserve(selected_.size());
    for (const Path& item : items) {
        if (contains(item)) out.push_back(item);
    }
    return out;
}
