#include "core/delete_plan.hpp"

#include "core/file_utils.hpp"
#include "platform/platform.hpp"

#include <algorithm>
#include <string_view>
#include <system_error>
#include <utility>

namespace {

namespace fs = std::filesystem;
using file_utils::utf8FromPath;

struct Link {
    bool isLink = false;
    fs::path target;           // Empty when unknown or missing.
    bool canOfferTarget = false;
};

Link readLink(const fs::path& item) {
    Link link;
    if (file_utils::isLinkPath(item)) {
        link.isLink = true;
        std::error_code ec;
        if (fs::exists(item, ec) && !ec) {  // Follows the link, so this is false when it is broken.
            link.target = file_utils::resolveFullPath(item);
            link.canOfferTarget = true;
        }
        return link;
    }
    const platform::ShellShortcutInfo shortcut = platform::resolveShellShortcut(item);
    link.isLink = shortcut.isShortcut;
    if (shortcut.targetExists) {
        link.target = shortcut.targetPath;
        link.canOfferTarget = !shortcut.hasArguments;  // With arguments it runs a program, so it isn't a link to a file.
    }
    return link;
}

std::string comparable(const fs::path& p) {
    std::string s = file_utils::asciiLower(utf8FromPath(fs::path(p.lexically_normal()).make_preferred()));
    while (!s.empty() && (s.back() == '\\' || s.back() == '/')) s.pop_back();
    return s;
}

// True if inner is outer, or is somewhere inside it.
bool isSameOrInside(const fs::path& inner, const fs::path& outer) {
    const std::string in = comparable(inner);
    const std::string out = comparable(outer);
    if (out.empty() || in.size() < out.size() || in.compare(0, out.size(), out) != 0) return false;
    return in.size() == out.size() || in[out.size()] == static_cast<char>(fs::path::preferred_separator);
}

bool isSafeToOffer(const fs::path& source, const std::vector<fs::path>& items) {
    if (!source.has_relative_path()) return false;  // A whole drive or share.
    if (isSameOrInside(platform::userHomeDir(), source)) return false;
    for (const fs::path& dir : platform::systemDirs()) {
        if (isSameOrInside(source, dir) || isSameOrInside(dir, source)) return false;
    }
    return std::none_of(items.begin(), items.end(),
            [&](const fs::path& item) { return isSameOrInside(item, source); });
}

std::string quoted(const fs::path& p) {
    return "\"" + utf8FromPath(p) + "\"";
}

}  // namespace

std::string countText(const size_t count, const std::string& singular, const std::string& plural) {
    return std::to_string(count) + " " + (count == 1 ? singular : plural);
}

DeletePlan planDelete(const std::vector<fs::path>& items) {
    DeletePlan plan;
    plan.items = items;

    std::vector<fs::path> fullItems;
    fullItems.reserve(items.size());
    for (const fs::path& item : items) fullItems.push_back(file_utils::resolveFullPathKeepLink(item));

    std::vector<fs::path> realFolders;
    std::vector<fs::path> targets;
    for (size_t i = 0; i < items.size(); i++) {
        const Link link = readLink(items[i]);
        if (link.isLink) {
            plan.links++;
            if (items.size() == 1) plan.linkTarget = link.target;
            if (link.canOfferTarget) targets.push_back(link.target);
            continue;
        }
        std::error_code ec;
        if (fs::is_directory(items[i], ec)) {
            plan.folders++;
            realFolders.push_back(fullItems[i]);
        }
    }

    std::erase_if(targets, [&](const fs::path& target) {
        return !isSafeToOffer(target, fullItems) ||
               std::any_of(realFolders.begin(), realFolders.end(),
                       [&](const fs::path& folder) { return isSameOrInside(target, folder); });
    });
    // Outer folders sort before what is inside them, so each target only needs checking against the ones kept so far.
    std::sort(targets.begin(), targets.end(),
            [](const fs::path& a, const fs::path& b) { return comparable(a) < comparable(b); });
    for (fs::path& target : targets) {
        if (std::any_of(plan.sources.begin(), plan.sources.end(),
                    [&](const fs::path& kept) { return isSameOrInside(target, kept); })) {
            continue;
        }
        std::error_code ec;
        if (fs::is_directory(target, ec)) plan.sourceFolders++;
        plan.sources.push_back(std::move(target));
    }
    return plan;
}

std::vector<fs::path> pathsToDelete(const DeletePlan& plan, const bool includeSources) {
    std::vector<fs::path> paths = plan.items;
    if (includeSources) paths.insert(paths.end(), plan.sources.begin(), plan.sources.end());
    return paths;
}

DeletePrompt describeDelete(const DeletePlan& plan) {
    DeletePrompt prompt;
    const size_t count = plan.items.size();
    const size_t sourceFiles = plan.sources.size() - plan.sourceFolders;
    const std::string unless = plan.sources.empty() ? "." : ", unless you check the box below.";

    if (count == 1) {
        const std::string name = quoted(plan.items[0].filename());
        if (plan.links == 0) {
            prompt.title = plan.folders > 0 ? "Delete Folder?" : "Delete File?";
            prompt.message = "Send " + name + " to the Recycle Bin?";
            return prompt;
        }
        prompt.title = "Delete Link?";
        prompt.message = name + " is a link" +
                (plan.linkTarget.empty() ? "" : " to " + quoted(plan.linkTarget)) +
                ", not the actual " + (plan.sourceFolders > 0 ? "folder" : "file") +
                ". Only the link goes to the Recycle Bin" + unless;
        if (!plan.sources.empty()) {
            prompt.checkboxLabel = plan.sourceFolders > 0
                    ? "Also delete the folder and its contents" : "Also delete the source file";
        }
        return prompt;
    }

    prompt.title = "Delete " + std::to_string(count) + " Items?";
    prompt.message = "Send " + std::to_string(count) + " items to the Recycle Bin?";
    if (plan.folders > 0) {
        prompt.message += " That includes " + countText(plan.folders, "folder", "folders") + ".";
    }
    if (plan.links > 0) {
        if (plan.links == count) {
            prompt.message += " These are all links, not the actual files. Only the links will be deleted" + unless;
        } else {
            prompt.message += " " + countText(plan.links, "is a link, not the actual file.", "are links, not the actual files.") +
                    " All " + std::to_string(count) + " selected items will be deleted, while the link targets will stay" + unless;
        }
    }
    if (!plan.sources.empty()) {
        prompt.checkboxLabel = "Also delete ";
        if (sourceFiles > 0) prompt.checkboxLabel += countText(sourceFiles, "source file", "source files");
        if (sourceFiles > 0 && plan.sourceFolders > 0) prompt.checkboxLabel += " and ";
        if (plan.sourceFolders > 0) {
            prompt.checkboxLabel += countText(plan.sourceFolders,
                    sourceFiles > 0 ? "folder" : "source folder", sourceFiles > 0 ? "folders" : "source folders");
        }
    }
    return prompt;
}
