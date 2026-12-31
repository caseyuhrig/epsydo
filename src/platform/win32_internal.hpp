#pragma once

#include "platform/platform.hpp"
#include "platform/win32_raii.hpp"

#include <filesystem>
#include <string>

namespace platform::win32_internal {

inline constexpr WORD kAppIconResourceId = 102;

struct AppIcons {
    UniqueIcon big;
    UniqueIcon smallIcon;
};

// --- Encoding & Line Ending Utilities (win32_system.cpp) ---
std::wstring utf8ToWide(const std::string& utf8);
std::string wideToUtf8(const std::wstring& wide);
std::string toPlatformLineEndings(const std::string& text);

// --- Console State (win32_system.cpp) ---
bool hasInheritedStderr();
void setHasInheritedStderr(bool inherited);

// --- Path Helper (win32_system.cpp) ---
std::filesystem::path fastFullPath(const std::filesystem::path& p);

// --- Window, Theme, Icon, & Font Helpers (win32_system.cpp) ---
HWND hwndOf(GLFWwindow* window);
bool isSystemDarkMode();
void applyImmersiveDarkTitleBar(HWND hwnd, bool darkMode);
AppIcons loadAppIcons();
UniqueFont createDpiGuiFont(
        HWND hwnd,
        int pointSize,
        const wchar_t* faceName,
        DWORD pitchAndFamily,
        int weight = FW_NORMAL);
void centerRectInBounds(const Rect& bounds, int width, int height, int& outX, int& outY);
void centerWindowOverOwner(HWND hwnd, HWND owner, const Rect& fallbackMonitorRect);

// --- GDI Bitmap / Icon Conversion Helpers (win32_shell_thumbs.cpp) ---
RgbaBitmap hbitmapToRgba(HBITMAP hbm);
RgbaBitmap hiconToRgba(HICON hIcon);
// Returns custom/special OS icons (big + small HICON) for path if it differs from the generic
// folder/file-type icon; returns empty AppIcons otherwise.
AppIcons loadCustomPathIcons(const std::filesystem::path& path, bool isDirectory);

}  // namespace platform::win32_internal
