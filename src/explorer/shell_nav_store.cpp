#include "explorer/shell_nav_store.hpp"

#include "core/file_utils.hpp"
#include "core/logging.hpp"

#include <utility>

std::string ShellNavStore::navIconKey(const platform::NavNode& node) {
    return !node.iconKey.empty() ? node.iconKey : ("node:" + std::to_string(node.id));
}

int ShellNavStore::findNavIconLayer(const FilamentRuntime& gfx, const platform::NavNode& node) const {
    return gfx.findIconLayer(navIconKey(node));
}

int ShellNavStore::getOrLoadNavIconLayer(FilamentRuntime& gfx, const platform::NavNode& node) {
    const std::string key = navIconKey(node);
    if (const int existing = gfx.findIconLayer(key); existing >= 0) {
        return existing;
    }
    const platform::RgbaBitmap bmp = platform::extractNavNodeIconRgba(node, UI_ICON_TEX_DIM);
    return gfx.uploadIconRgba(key, bmp);
}

int ShellNavStore::getOrLoadFolderIconLayer(FilamentRuntime& gfx, const std::filesystem::path& dir) {
    if (dir.empty()) return defaultFolderIconLayer;
    const std::string key = "tabdir:" + utf8FromPath(dir);
    if (const int existing = gfx.findIconLayer(key); existing >= 0) {
        return existing;
    }
    const platform::PathIconResult res = platform::extractPathIconRgba(dir, /*isDirectory=*/true, UI_ICON_TEX_DIM);
    if (res.isCustom && !res.bitmap.rgba.empty()) {
        const int layer = gfx.uploadIconRgba(key, res.bitmap);
        if (layer >= 0) return layer;
    }
    gfx.aliasIconKey(key, defaultFolderIconLayer);
    return defaultFolderIconLayer;
}

void ShellNavStore::ensureLoaded(FilamentRuntime& gfx) {
    if (initialized) return;
    initialized = true;
    templateRoots.clear();

    std::vector<platform::NavNode> roots = platform::loadRootNavNodes();
    templateRoots.reserve(roots.size());
    for (platform::NavNode& r : roots) {
        NavTreeItem item;
        item.node = std::move(r);
        item.depth = 0;
        getOrLoadNavIconLayer(gfx, item.node);
        if (defaultFolderIconLayer < 0 && !item.node.fsPath.empty()) {
            defaultFolderIconLayer = getOrLoadNavIconLayer(gfx, item.node);
        }
        const bool autoExpand = item.node.isHomeRoot ||
                item.node.label == "This PC" ||
                item.node.label == "Computer";
        if (autoExpand && item.node.hasChildren) {
            std::vector<platform::NavNode> kids = platform::loadChildNavNodes(item.node);
            item.childrenLoaded = true;
            item.expanded = !kids.empty();
            item.children.reserve(kids.size());
            for (platform::NavNode& k : kids) {
                NavTreeItem child;
                child.node = std::move(k);
                child.depth = 1;
                getOrLoadNavIconLayer(gfx, child.node);
                item.children.push_back(std::move(child));
            }
        }
        templateRoots.push_back(std::move(item));
    }
    app_log::logInfo("Loaded OS Shell Namespace tree: roots=" + std::to_string(templateRoots.size()));
}

bool ShellNavStore::erasePinnedNode(std::vector<NavTreeItem>& items, const platform::NavNode& target) {
    bool removedAny = false;
    for (auto it = items.begin(); it != items.end(); ) {
        const bool sameNode = it->node.isPinned && (
                (target.id != 0 && it->node.id == target.id) ||
                (!target.opaqueId.empty() && it->node.opaqueId == target.opaqueId) ||
                (!target.fsPath.empty() && !it->node.fsPath.empty() && pathsEqual(it->node.fsPath, target.fsPath)));
        if (sameNode) {
            it = items.erase(it);
            removedAny = true;
            continue;
        }
        if (erasePinnedNode(it->children, target)) {
            removedAny = true;
            if (it->children.empty() && it->childrenLoaded && !it->node.isHomeRoot) {
                it->node.hasChildren = false;
                it->expanded = false;
            }
        }
        ++it;
    }
    return removedAny;
}
