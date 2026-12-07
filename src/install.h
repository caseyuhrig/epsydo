#pragma once

#include <string>

struct InstallResult {
    bool success = false;
    bool openedDefaultAppsSettings = false;
    std::string summary;
};

// Installs epsydo to ~/.epsydo/bin/epsydo.exe, adds ~/.epsydo/bin to PATH,
// and registers epsydo for supported image types in Windows Explorer & Default Apps.
// Idempotent: safe to re-run from any folder to update or repair the installation.
InstallResult runInstall();

// Removes PATH entry, Windows registry associations/context menu entries, and the entire ~/.epsydo folder
// (including cached thumbnails and installed executable).
InstallResult runUninstall();
