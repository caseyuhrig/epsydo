#include "platform/platform.hpp"
#include "core/file_utils.hpp"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include "platform/win32_internal.hpp"
#include "platform/win32_raii.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace platform {

namespace {

bool gHasInheritedStderr = false;

std::string formatWinFileTime(const FILETIME& ft) {
    FILETIME localFt{};
    SYSTEMTIME st{};
    if (!FileTimeToLocalFileTime(&ft, &localFt) || !FileTimeToSystemTime(&localFt, &st)) {
        return {};
    }
    char buf[64];
    std::snprintf(buf, sizeof buf, "%04u-%02u-%02u %02u:%02u:%02u",
            st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

uint64_t fileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

}  // namespace

namespace win32_internal {

std::wstring utf8ToWide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (needed <= 0) {
        codePage = CP_ACP;
        flags = 0;
        needed = MultiByteToWideChar(codePage, flags, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    }
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(codePage, flags, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string wideToUtf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    const int needed = WideCharToMultiByte(
            CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(
            CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string toPlatformLineEndings(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 32);
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '\r') {
            out += "\r\n";
            if (i + 1 < text.size() && text[i + 1] == '\n') i++;
        } else if (text[i] == '\n') {
            out += "\r\n";
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

bool hasInheritedStderr() {
    return gHasInheritedStderr;
}

void setHasInheritedStderr(const bool inherited) {
    gHasInheritedStderr = inherited;
}

std::filesystem::path fastFullPath(const std::filesystem::path& p) {
    if (p.empty()) return {};
    if (p.is_absolute()) return p.lexically_normal();
    return file_utils::resolveFullPath(p);
}

HWND hwndOf(GLFWwindow* window) {
    return window != nullptr ? glfwGetWin32Window(window) : nullptr;
}

bool isSystemDarkMode() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    const LONG status = RegGetValueW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            L"AppsUseLightTheme",
            RRF_RT_REG_DWORD,
            nullptr,
            &value,
            &size);
    return status == ERROR_SUCCESS && value == 0;
}

void applyImmersiveDarkTitleBar(HWND hwnd, const bool darkMode) {
    if (hwnd == nullptr) return;
    const BOOL useDark = darkMode ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &useDark, sizeof(useDark)))) {
        DwmSetWindowAttribute(hwnd, 19, &useDark, sizeof(useDark));
    }
}

AppIcons loadAppIcons() {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    AppIcons icons;
    icons.big.reset(static_cast<HICON>(LoadImageW(
            instance, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
            GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR)));
    icons.smallIcon.reset(static_cast<HICON>(LoadImageW(
            instance, MAKEINTRESOURCEW(kAppIconResourceId), IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR)));
    return icons;
}

UniqueFont createDpiGuiFont(
        HWND hwnd,
        const int pointSize,
        const wchar_t* faceName,
        const DWORD pitchAndFamily,
        const int weight) {
    UniqueWindowDc dc = UniqueWindowDc::fromWindow(hwnd);
    const int dpi = dc ? GetDeviceCaps(dc.get(), LOGPIXELSY) : 96;
    return UniqueFont(CreateFontW(
            -MulDiv(pointSize, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, pitchAndFamily, faceName));
}

void centerRectInBounds(const Rect& bounds, const int width, const int height, int& outX, int& outY) {
    outX = bounds.x + (bounds.width - width) / 2;
    outY = bounds.y + (bounds.height - height) / 2;
}

void centerWindowOverOwner(HWND hwnd, HWND owner, const Rect& fallbackMonitorRect) {
    if (hwnd == nullptr || !IsWindow(hwnd)) return;
    RECT winRc{};
    if (!GetWindowRect(hwnd, &winRc)) return;
    const int winW = winRc.right - winRc.left;
    const int winH = winRc.bottom - winRc.top;

    Rect anchor = fallbackMonitorRect;
    if (owner != nullptr && IsWindow(owner) && IsWindowVisible(owner) && !IsIconic(owner)) {
        RECT ownerRc{};
        if (GetWindowRect(owner, &ownerRc) &&
            (ownerRc.right - ownerRc.left) > 16 &&
            (ownerRc.bottom - ownerRc.top) > 16) {
            anchor.x = ownerRc.left;
            anchor.y = ownerRc.top;
            anchor.width = ownerRc.right - ownerRc.left;
            anchor.height = ownerRc.bottom - ownerRc.top;
        }
    }

    int x = 0;
    int y = 0;
    centerRectInBounds(anchor, winW, winH, x, y);
    SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

}  // namespace win32_internal

// ---- Paths, Arguments, Console, & Process Utilities ----

std::vector<std::filesystem::path> systemDirs() {
    std::vector<std::filesystem::path> dirs;
    for (const wchar_t* name : {L"SystemRoot", L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432", L"ProgramData"}) {
        wchar_t buf[MAX_PATH]{};
        const DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH);
        if (n > 0 && n < MAX_PATH) dirs.emplace_back(buf);
    }
    return dirs;
}

std::filesystem::path userHomeDir() {
    if (const wchar_t* profile = _wgetenv(L"USERPROFILE"); profile != nullptr && *profile != L'\0') {
        return std::filesystem::path(profile);
    }
    const wchar_t* drive = _wgetenv(L"HOMEDRIVE");
    const wchar_t* path = _wgetenv(L"HOMEPATH");
    if (drive != nullptr && path != nullptr) {
        return std::filesystem::path(std::wstring(drive) + std::wstring(path));
    }
    win32_internal::UniqueCoTaskMem<PWSTR> known;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, known.put())) && known) {
        return std::filesystem::path(known.get());
    }
    std::error_code ec;
    return std::filesystem::temp_directory_path(ec);
}

std::filesystem::path defaultUiFontPath() {
    wchar_t winDir[MAX_PATH] = {};
    const UINT len = GetWindowsDirectoryW(winDir, MAX_PATH);
    std::filesystem::path fontsDir = (len > 0 && len < MAX_PATH)
            ? (std::filesystem::path(winDir) / L"Fonts")
            : std::filesystem::path(L"C:\\Windows\\Fonts");
    const wchar_t* candidates[] = {
        L"segoeui.ttf",
        L"SegUIVar.ttf",
        L"arial.ttf",
        L"tahoma.ttf",
    };
    std::error_code ec;
    for (const wchar_t* name : candidates) {
        const std::filesystem::path p = fontsDir / name;
        if (std::filesystem::exists(p, ec) && !ec) {
            return p;
        }
        ec.clear();
    }
    return fontsDir / L"segoeui.ttf";
}

std::filesystem::path defaultUiBoldFontPath() {
    wchar_t winDir[MAX_PATH] = {};
    const UINT len = GetWindowsDirectoryW(winDir, MAX_PATH);
    std::filesystem::path fontsDir = (len > 0 && len < MAX_PATH)
            ? (std::filesystem::path(winDir) / L"Fonts")
            : std::filesystem::path(L"C:\\Windows\\Fonts");
    const wchar_t* candidates[] = {
        L"segoeuib.ttf",
        L"arialbd.ttf",
        L"tahomabd.ttf",
    };
    std::error_code ec;
    for (const wchar_t* name : candidates) {
        const std::filesystem::path p = fontsDir / name;
        if (std::filesystem::exists(p, ec) && !ec) {
            return p;
        }
        ec.clear();
    }
    return {};
}

std::filesystem::path defaultUiIconFontPath() {
    wchar_t winDir[MAX_PATH] = {};
    const UINT len = GetWindowsDirectoryW(winDir, MAX_PATH);
    std::filesystem::path fontsDir = (len > 0 && len < MAX_PATH)
            ? (std::filesystem::path(winDir) / L"Fonts")
            : std::filesystem::path(L"C:\\Windows\\Fonts");
    const wchar_t* candidates[] = {
        L"SegoeIcons.ttf",  // Windows 11 Segoe Fluent Icons
        L"segmdl2.ttf",     // Windows 10 Segoe MDL2 Assets fallback
    };
    std::error_code ec;
    for (const wchar_t* name : candidates) {
        const std::filesystem::path p = fontsDir / name;
        if (std::filesystem::exists(p, ec) && !ec) {
            return p;
        }
        ec.clear();
    }
    return {};
}

std::vector<std::filesystem::path> defaultUiFallbackFontPaths() {
    wchar_t winDir[MAX_PATH] = {};
    const UINT len = GetWindowsDirectoryW(winDir, MAX_PATH);
    std::filesystem::path fontsDir = (len > 0 && len < MAX_PATH)
            ? (std::filesystem::path(winDir) / L"Fonts")
            : std::filesystem::path(L"C:\\Windows\\Fonts");

    std::vector<std::filesystem::path> out;
    std::error_code ec;
    auto pushIfExists = [&](const wchar_t* name) -> bool {
        const std::filesystem::path p = fontsDir / name;
        if (std::filesystem::exists(p, ec) && !ec) {
            out.push_back(p);
            return true;
        }
        ec.clear();
        return false;
    };

    // Symbols & geometric/emoji silhouettes first (e.g. ⚡, ★, arrows).
    pushIfExists(L"seguisym.ttf");
    pushIfExists(L"seguiemj.ttf");

    // Pick one installed CJK/fullwidth font (covers fullwidth punctuation like ｜, ：, 【】, and CJK).
    const wchar_t* cjkCandidates[] = {
        L"YuGothR.ttc",
        L"malgun.ttf",
        L"msyh.ttc",
        L"msgothic.ttc",
    };
    for (const wchar_t* name : cjkCandidates) {
        if (pushIfExists(name)) break;
    }
    return out;
}

std::filesystem::path epsydoHomeDir() {
    return userHomeDir() / L".epsydo";
}

std::filesystem::path epsydoLogDir() {
    const std::filesystem::path dir = epsydoHomeDir() / L"log";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::vector<std::string> commandLineArgs(int, char**) {
    std::vector<std::string> args;
    int wargc = 0;
    LPWSTR* wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (wargv == nullptr) return args;
    for (int i = 1; i < wargc; i++) {
        if (wargv[i] != nullptr) {
            args.push_back(win32_internal::wideToUtf8(std::wstring(wargv[i])));
        }
    }
    LocalFree(wargv);
    return args;
}

uint32_t currentProcessId() {
    return static_cast<uint32_t>(GetCurrentProcessId());
}

uint32_t currentThreadId() {
    return static_cast<uint32_t>(GetCurrentThreadId());
}

void setCurrentThreadLowPriority() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
}

void setCurrentThreadAudioPriority() {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
}

std::string formatLocalTimestamp(const bool filenameSafe) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char buf[64];
    if (filenameSafe) {
        std::snprintf(buf, sizeof buf, "%04u%02u%02u-%02u%02u%02u",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    } else {
        std::snprintf(buf, sizeof buf, "%04u-%02u-%02u %02u:%02u:%02u.%03u",
                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    }
    return buf;
}

void initConsoleState() {
    HANDLE inheritedStderr = GetStdHandle(STD_ERROR_HANDLE);
    win32_internal::setHasInheritedStderr(
            inheritedStderr != nullptr && inheritedStderr != INVALID_HANDLE_VALUE);
}

bool writeConsole(const std::string& text) {
    std::string formatted = win32_internal::toPlatformLineEndings(text);
    // Always terminate console messages with a CRLF so the terminal prompt never runs onto the same line.
    if (!formatted.empty() && (formatted.size() < 2 || formatted.compare(formatted.size() - 2, 2, "\r\n") != 0)) {
        formatted += "\r\n";
    }

    auto writeToHandle = [&](HANDLE h) -> bool {
        if (h == nullptr || h == INVALID_HANDLE_VALUE) return false;
        DWORD mode = 0;
        if (GetConsoleMode(h, &mode) != 0) {
            const std::wstring wide = win32_internal::utf8ToWide(formatted);
            if (wide.empty()) return formatted.empty();
            DWORD written = 0;
            return WriteConsoleW(
                           h, wide.data(), static_cast<DWORD>(wide.size()), &written, nullptr) != 0 &&
                   written > 0;
        }
        const DWORD fileType = GetFileType(h);
        if (fileType != FILE_TYPE_DISK && fileType != FILE_TYPE_PIPE) {
            return false;
        }
        if (formatted.empty()) return true;
        DWORD written = 0;
        return WriteFile(
                       h, formatted.data(), static_cast<DWORD>(formatted.size()), &written, nullptr) != 0 &&
               written > 0;
    };

    const bool inherited = win32_internal::hasInheritedStderr();
    if (inherited && writeToHandle(GetStdHandle(STD_ERROR_HANDLE))) {
        return true;
    }
    if (writeToHandle(GetStdHandle(STD_OUTPUT_HANDLE))) {
        return true;
    }

    bool attachedHere = false;
    bool hasConsole = (GetConsoleWindow() != nullptr);
    if (!hasConsole) {
        if (AttachConsole(ATTACH_PARENT_PROCESS) != 0) {
            attachedHere = true;
            hasConsole = true;
        } else if (GetLastError() == ERROR_ACCESS_DENIED) {
            // Process is already attached to a console (e.g. headless ConPTY without a visible window).
            hasConsole = true;
        }
    }

    if (hasConsole) {
        bool wrote = false;
        {
            win32_internal::UniqueHandle console(CreateFileW(
                    L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
            if (console) {
                wrote = writeToHandle(console.get());
            }
        }
        if (!wrote) {
            wrote = writeToHandle(GetStdHandle(STD_OUTPUT_HANDLE));
        }
        if (!wrote && inherited) {
            wrote = writeToHandle(GetStdHandle(STD_ERROR_HANDLE));
        }
        if (attachedHere) {
            FreeConsole();
        }
        return wrote;
    }
    return false;
}

void showMessageDialog(GLFWwindow* ownerWindow, const std::string& title, const std::string& message, const bool isError) {
    const std::wstring wTitle = win32_internal::utf8ToWide(title);
    const std::wstring wMsg = win32_internal::utf8ToWide(message);
    UINT flags = MB_OK | (isError ? MB_ICONERROR : MB_ICONINFORMATION);
    if (ownerWindow == nullptr) flags |= MB_TOPMOST;
    MessageBoxW(win32_internal::hwndOf(ownerWindow), wMsg.c_str(), wTitle.c_str(), flags);
}

// ---- System, Theme, Monitors, Input, & Filesystem Metadata ----

SystemThemeInfo querySystemThemeInfo() {
    SystemThemeInfo info;
    info.darkMode = win32_internal::isSystemDarkMode();

    DWORD regAccent = 0;
    DWORD size = sizeof(regAccent);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
            L"AccentColor", RRF_RT_REG_DWORD, nullptr, &regAccent, &size) == ERROR_SUCCESS) {
        // AccentColor is stored as ABGR in the registry.
        info.accentR = static_cast<uint8_t>(regAccent & 0xFFu);
        info.accentG = static_cast<uint8_t>((regAccent >> 8) & 0xFFu);
        info.accentB = static_cast<uint8_t>((regAccent >> 16) & 0xFFu);
    } else {
        DWORD colorization = 0;
        BOOL opaque = FALSE;
        if (SUCCEEDED(DwmGetColorizationColor(&colorization, &opaque))) {
            info.accentR = static_cast<uint8_t>((colorization >> 16) & 0xFFu);
            info.accentG = static_cast<uint8_t>((colorization >> 8) & 0xFFu);
            info.accentB = static_cast<uint8_t>(colorization & 0xFFu);
        }
    }

    DWORD prevalence = 0;
    size = sizeof(prevalence);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\DWM",
            L"ColorPrevalence", RRF_RT_REG_DWORD, nullptr, &prevalence, &size) == ERROR_SUCCESS) {
        info.accentOnBorder = (prevalence != 0);
    }
    return info;
}

Rect monitorBoundsAtCursor() {
    Rect out{0, 0, 1920, 1080};
    POINT pt{};
    if (!GetCursorPos(&pt)) {
        pt = {0, 0};
    }
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon != nullptr && GetMonitorInfoW(mon, &mi)) {
        out.x = mi.rcMonitor.left;
        out.y = mi.rcMonitor.top;
        out.width = mi.rcMonitor.right - mi.rcMonitor.left;
        out.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
    }
    return out;
}

Rect monitorWorkAreaAtPoint(const int screenX, const int screenY) {
    Rect out{0, 0, 1920, 1080};
    POINT pt{screenX, screenY};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon != nullptr && GetMonitorInfoW(mon, &mi)) {
        out.x = mi.rcWork.left;
        out.y = mi.rcWork.top;
        out.width = mi.rcWork.right - mi.rcWork.left;
        out.height = mi.rcWork.bottom - mi.rcWork.top;
    }
    return out;
}

Rect monitorWorkAreaAtCursor() {
    POINT pt{};
    if (!GetCursorPos(&pt)) {
        pt = {0, 0};
    }
    return monitorWorkAreaAtPoint(pt.x, pt.y);
}

bool cursorScreenPos(int& outX, int& outY) {
    POINT pt{};
    if (!GetCursorPos(&pt)) return false;
    outX = pt.x;
    outY = pt.y;
    return true;
}

bool isPrimaryMouseButtonDown() {
    const int vk = GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

bool isControlKeyDown() {
    return (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
}

bool isHiddenDirectory(const std::filesystem::path& dirPath) {
    const DWORD attrs = GetFileAttributesW(dirPath.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_HIDDEN) != 0;
}

bool isHiddenFile(const std::filesystem::path& filePath) {
    const DWORD attrs = GetFileAttributesW(filePath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    return (attrs & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
}

bool isReadableLocalFile(const std::filesystem::path& fullPath) {
    if (fullPath.empty()) return false;
    const DWORD attrs = GetFileAttributesW(fullPath.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) return false;
#ifdef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
    if ((attrs & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0) return false;
#endif
#ifdef FILE_ATTRIBUTE_RECALL_ON_OPEN
    if ((attrs & FILE_ATTRIBUTE_RECALL_ON_OPEN) != 0) return false;
#endif
    return true;
}

FileTimes queryFileTimes(const std::filesystem::path& filePath) {
    FileTimes result;
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExW(filePath.c_str(), GetFileExInfoStandard, &attr)) {
        return result;
    }
    if ((attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return result;
    }
    result.valid = true;
    result.sizeBytes = (static_cast<uint64_t>(attr.nFileSizeHigh) << 32) | static_cast<uint64_t>(attr.nFileSizeLow);
    result.lastWriteTicks = fileTimeToU64(attr.ftLastWriteTime);
    result.creationTicks = fileTimeToU64(attr.ftCreationTime);
    result.modifiedLocalText = formatWinFileTime(attr.ftLastWriteTime);
    result.createdLocalText = formatWinFileTime(attr.ftCreationTime);
    return result;
}

std::string utf16BytesToUtf8(const uint8_t* data, const size_t byteLen, const bool littleEndian) {
    const size_t wcharCount = byteLen / 2u;
    if (data == nullptr || wcharCount == 0) return {};
    std::wstring wide;
    wide.reserve(wcharCount);
    for (size_t i = 0; i < wcharCount; i++) {
        const uint16_t code = littleEndian
                ? static_cast<uint16_t>(data[i * 2u] | (static_cast<uint16_t>(data[i * 2u + 1u]) << 8))
                : static_cast<uint16_t>((static_cast<uint16_t>(data[i * 2u]) << 8) | data[i * 2u + 1u]);
        if (code == 0) break;
        wide.push_back(static_cast<wchar_t>(code));
    }
    return win32_internal::wideToUtf8(wide);
}

int caseInsensitiveCompare(const std::string& a, const std::string& b) {
    const std::wstring wa = win32_internal::utf8ToWide(a);
    const std::wstring wb = win32_internal::utf8ToWide(b);
    // CompareStringOrdinal(..., TRUE) performs locale-independent Unicode case-folding.
    const int cmp = CompareStringOrdinal(
            wa.data(), static_cast<int>(wa.size()),
            wb.data(), static_cast<int>(wb.size()),
            TRUE);
    if (cmp == 0) {
        return _wcsicmp(wa.c_str(), wb.c_str());
    }
    return cmp - CSTR_EQUAL;
}

void revealInFileManager(const std::filesystem::path& filePath) {
    if (filePath.empty()) return;
    std::filesystem::path full = file_utils::resolveFullPath(filePath);
    full.make_preferred();
    const std::wstring widePath = full.wstring();

    win32_internal::ScopedComSta com;
    if (com.ok()) {
        win32_internal::UniquePidl pidl(ILCreateFromPathW(widePath.c_str()));
        if (pidl && SUCCEEDED(SHOpenFolderAndSelectItems(pidl.get(), 0, nullptr, 0))) {
            return;
        }
    }

    const std::wstring args = L"/select,\"" + widePath + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

bool openFileWithDefaultApp(const std::filesystem::path& filePath) {
    if (filePath.empty()) return false;
    const std::filesystem::path full = file_utils::resolveFullPath(filePath);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = full.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

ShellShortcutInfo resolveShellShortcut(const std::filesystem::path& filePath) {
    ShellShortcutInfo info;
    if (filePath.empty() || file_utils::lowerExtensionUtf8(filePath) != ".lnk") {
        return info;
    }
    info.isShortcut = true;

    win32_internal::ScopedComSta com;
    if (!com.ok()) return info;

    Microsoft::WRL::ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || !link) {
        return info;
    }
    Microsoft::WRL::ComPtr<IPersistFile> persistFile;
    if (FAILED(link.As(&persistFile)) || !persistFile) {
        return info;
    }

    const std::filesystem::path fullLnk = file_utils::resolveFullPath(filePath);
    if (FAILED(persistFile->Load(fullLnk.c_str(), STGM_READ))) {
        return info;
    }

    // Check whether the shortcut passes command-line arguments (e.g. app launchers).
    wchar_t argsBuf[2048]{};
    if (SUCCEEDED(link->GetArguments(argsBuf, static_cast<int>(ARRAYSIZE(argsBuf))))) {
        for (const wchar_t* p = argsBuf; *p != L'\0'; ++p) {
            if (*p != L' ' && *p != L'\t' && *p != L'\r' && *p != L'\n') {
                info.hasArguments = true;
                break;
            }
        }
    }

    // Resolve filesystem target without invoking IShellLinkW::Resolve (never blocks on dead shares or shows UI).
    std::wstring resolvedWide;
    wchar_t pathBuf[32768]{};
    if (SUCCEEDED(link->GetPath(pathBuf, static_cast<int>(ARRAYSIZE(pathBuf)), nullptr, SLGP_RAWPATH)) &&
        pathBuf[0] != L'\0') {
        wchar_t expanded[32768]{};
        const DWORD n = ExpandEnvironmentStringsW(pathBuf, expanded, static_cast<DWORD>(ARRAYSIZE(expanded)));
        if (n > 0 && n < ARRAYSIZE(expanded)) {
            resolvedWide.assign(expanded);
        } else {
            resolvedWide.assign(pathBuf);
        }
    }

    // Known Folder shortcuts (such as "3D Objects - Shortcut.lnk") often store a PIDL instead of a raw path.
    if (resolvedWide.empty()) {
        win32_internal::UniquePidl pidl;
        if (SUCCEEDED(link->GetIDList(pidl.put())) && pidl) {
            win32_internal::UniqueCoTaskMem<PWSTR> fsName;
            if (SUCCEEDED(SHGetNameFromIDList(pidl.get(), SIGDN_FILESYSPATH, fsName.put())) &&
                fsName && fsName.get()[0] != L'\0') {
                resolvedWide.assign(fsName.get());
            }
        }
    }

    if (!resolvedWide.empty()) {
        while (resolvedWide.size() > 3 && (resolvedWide.back() == L'\\' || resolvedWide.back() == L'/')) {
            resolvedWide.pop_back();
        }
        info.hasTargetPath = true;
        info.targetPath = file_utils::resolveFullPath(std::filesystem::path(resolvedWide));
        std::error_code ec;
        info.targetExists = std::filesystem::exists(info.targetPath, ec) && !ec;
        if (info.targetExists) {
            ec.clear();
            info.targetIsDirectory = std::filesystem::is_directory(info.targetPath, ec) && !ec;
        }
    }
    return info;
}

}  // namespace platform
