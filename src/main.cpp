// epsydo: a GPU-accelerated File Explorer and media viewer built on Filament and GLFW.
//
// Usage:
//   epsydo.exe [path/to/image-or-folder]
//   epsydo.exe install
//   epsydo.exe uninstall

#include "core/folder_index.hpp"
#include "core/install.hpp"
#include "core/logging.hpp"
#include "core/settings.hpp"
#include "explorer/explorer_types.hpp"
#include "explorer/explorer_app.hpp"
#include "explorer/explorer_window.hpp"
#include "media/image_io.hpp"
#include "platform/platform.hpp"

#include <utils/Panic.h>

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {

void onFilamentPanic(void*, const utils::Panic& panic) {
    app_log::reportFatalException(panic.what(), "Filament Panic");
    std::_Exit(1);
}

struct CommandLineOptions {
    bool install = false;
    bool uninstall = false;
    std::filesystem::path imagePath;
};

CommandLineOptions parseCommandLine(const int argc, char** argv) {
    CommandLineOptions options;
    const std::vector<std::string> args = platform::commandLineArgs(argc, argv);
    for (const std::string& arg : args) {
        if (arg == "install") {
            options.install = true;
        } else if (arg == "uninstall") {
            options.uninstall = true;
        } else if (options.imagePath.empty()) {
            // Windows Explorer expands "%V" / "%1" on a drive root as "C:\", whose \" is parsed as a
            // trailing quote ("C:\"") by CommandLineToArgvW; restore it cleanly to "C:\".
            std::string cleaned = arg;
            while (!cleaned.empty() && cleaned.back() == '"') cleaned.pop_back();
            if (cleaned.size() == 2 && cleaned[1] == ':') cleaned.push_back('\\');
            options.imagePath = pathFromUtf8(cleaned);
        }
    }
    return options;
}

}  // namespace

int main(int argc, char** argv) {
    platform::initConsoleState();

    const CommandLineOptions options = parseCommandLine(argc, argv);
    if (options.install || options.uninstall) {
        const InstallResult result = options.uninstall ? runUninstall() : runInstall();
        const bool wroteConsole = platform::writeConsole(result.summary);
        if (!wroteConsole) {
            const char* title = options.uninstall
                    ? (result.success ? "epsydo uninstalled" : "epsydo uninstall failed")
                    : (result.success ? "epsydo installed" : "epsydo install failed");
            platform::showMessageDialog(nullptr, title, result.summary, !result.success);
        }
        return result.success ? 0 : 1;
    }

    app_log::initLogging();
    utils::Panic::setPanicHandler(onFilamentPanic, nullptr);

    log(std::string("=== epsydo started (build ") + __DATE__ + " " + __TIME__ + ") ===");

    std::filesystem::path cleanTarget;
    if (options.imagePath.empty()) {
        cleanTarget = stripTrailingSeparators(platform::userHomeDir());
        log("Startup with no args -> launching Explorer View at home folder: " + utf8FromPath(cleanTarget));
    } else {
        cleanTarget = stripTrailingSeparators(options.imagePath);
        log("Startup target: " + utf8FromPath(cleanTarget));
    }
    std::error_code fsEc;
    if (!std::filesystem::exists(cleanTarget, fsEc) || fsEc) {
        logError("Startup target does not exist: " + utf8FromPath(cleanTarget));
        app_log::shutdownLogging();
        showUserMessage("Path does not exist: " + utf8FromPath(cleanTarget), true);
        return 1;
    }
    const platform::ShellShortcutInfo startupLnk = platform::resolveShellShortcut(cleanTarget);
    if (startupLnk.isShortcut && !startupLnk.hasArguments && startupLnk.targetExists &&
        (startupLnk.targetIsDirectory || FolderIndex::isSupportedImageExtension(startupLnk.targetPath))) {
        cleanTarget = startupLnk.targetPath;
    }

    ExplorerStartupTarget target;
    target.path = cleanTarget;
    if (std::filesystem::is_directory(cleanTarget, fsEc) && !fsEc) {
        target.isDirectory = true;
        target.launchedIntoExplorer = true;
        const AppSettings initSettings = SettingsStore::loadForFolder(cleanTarget);
        FolderIndex probe;
        probe.setSortOrder(
                initSettings.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified,
                std::nullopt,
                initSettings.sortAscending);
        probe.setDirectory(cleanTarget);
        target.folderDirs = probe.allDirectories();
        target.folderAllFiles = probe.allNonDirectoryFiles();
        log("Startup directory indexed: dirs=" + std::to_string(target.folderDirs.size())
                + ", files=" + std::to_string(target.folderAllFiles.size()));
    } else {
        std::error_code sizeEc;
        if (std::filesystem::file_size(cleanTarget, sizeEc) == 0 && !sizeEc) {
            logError("Startup image file is empty: " + utf8FromPath(cleanTarget));
            app_log::shutdownLogging();
            showUserMessage("Image file is empty: " + utf8FromPath(cleanTarget), true);
            return 1;
        }
        target.image = decodeImageFile(cleanTarget, /*decodeAnimation=*/true);
        if (target.image.pixels == nullptr) {
            logError("Startup image decode failed: " + utf8FromPath(cleanTarget) + " (" + target.image.error + ")");
            app_log::shutdownLogging();
            showUserMessage(target.image.error, true);
            return 1;
        }
    }

    try {
        ExplorerApp app;
        app.run(std::move(target));
    } catch (const std::exception& error) {
        app_log::reportFatalException(error.what(), "Unhandled std::exception in main");
        return 1;
    } catch (...) {
        app_log::reportFatalException("Unknown exception in main", "Unhandled exception in main");
        return 1;
    }

    app_log::shutdownLogging();
    log("=== epsydo exited cleanly ===");
    return 0;
}
