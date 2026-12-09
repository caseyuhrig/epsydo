// epsydo: a minimal Vulkan image viewer built on Filament and GLFW.
//
// Usage:
//   epsydo.exe <path/to/image-or-folder>
//   epsydo.exe install
//   epsydo.exe uninstall
//
// Controls:
//   Drag window background with LMB  Move window (normal & thumbnail modes)
//   Drag window edges/corners        Resize window (normal & thumbnail modes)
//   Right-click                      Context menu (File, Delete, Favorites, Thumbnails, View Size, Sort, Quit)
//   Drag-and-drop image file         Load image (auto-sizes to 80% & centers window)
//   Right / Left arrow               Next / previous image (or move selection in Thumbnail View)
//   Up / Down / PgUp / PgDn / Wheel  Navigate & scroll in Thumbnail View
//   I                                Toggle Image Metadata window
//   D                                Delete image to Recycle Bin
//   Space                            Toggle favorite on active/selected image (~/.epsydo/favorites.txt)
//   [ / ]                            Previous / next favorite in current folder
//   M                                Move all favorites in current folder to a chosen folder
//   T                                Toggle between Image View and Thumbnail View
//   B                                Toggle solid black / transparent background (Image View)
//   S                                Cycle sort order (Last Modified / Name)
//   Enter / Double-click             Open selected thumbnail or subfolder
//   Backspace / Mouse Back / Alt+Up  Go up one folder (Thumbnail View)
//   Alt+Enter / F11                  Cycle view size (80% fit -> Fullscreen -> Actual size)
//   Esc                              Return to normal Image View
//   Q                                Close

#include "favorites.h"
#include "folder_index.h"
#include "folder_watcher.h"
#include "image_io.h"
#include "install.h"
#include "metadata.h"
#include "thumb_cache.h"

#include <filament/Box.h>
#include <filament/Camera.h>
#include <filament/Engine.h>
#include <filament/IndexBuffer.h>
#include <filament/Material.h>
#include <filament/MaterialInstance.h>
#include <filament/RenderableManager.h>
#include <filament/Renderer.h>
#include <filament/Scene.h>
#include <filament/SwapChain.h>
#include <filament/Texture.h>
#include <filament/TextureSampler.h>
#include <filament/TransformManager.h>
#include <filament/VertexBuffer.h>
#include <filament/View.h>
#include <filament/Viewport.h>
#include <backend/BufferDescriptor.h>
#include <backend/PixelBufferDescriptor.h>
#include <math/mat4.h>
#include <math/vec3.h>
#include <utils/Entity.h>
#include <utils/EntityManager.h>
#include <utils/Panic.h>

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

// After Filament's headers so Win32 macros do not collide with Filament identifiers.
#include <windows.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <timeapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

using filament::math::float3;
using filament::math::mat4f;

constexpr uint8_t IMAGE_MATERIAL[] = {
#include "image_material.inc"
};

constexpr uint8_t THUMB_GRID_MATERIAL[] = {
#include "thumb_grid_material.inc"
};

constexpr uint8_t STAR_MATERIAL[] = {
#include "star_material.inc"
};

constexpr wchar_t LOG_FILENAME[] = L"epsydo.log";
constexpr wchar_t STDERR_LOG_FILENAME[] = L"epsydo_stderr.log";

constexpr int DEFAULT_WINDOW_WIDTH = 800;
constexpr int DEFAULT_WINDOW_HEIGHT = 600;
constexpr int MIN_WINDOW_SIZE = 64;
constexpr int RESIZE_BORDER_PX = 8;
constexpr double MAX_FIT_SCREEN_FRACTION = 0.80;
// One extra row below the monitor prevents Windows from promoting a monitor-sized borderless window
// into OS-level exclusive fullscreen.
constexpr int WINDOW_ROWS_BELOW_MONITOR = 1;

// Dark neutral background shown behind transparent images, letterbox margins, and thumbnail grid.
constexpr float CLEAR_SRGB = 0.08f;
constexpr float CLEAR_LINEAR = 0.007f;

// Thumbnail grid GPU cache sizing & runtime-configurable layout (borders/insets default to 0).
// 1024 layers keeps ~15-25 full pages resident in VRAM so paging back and forth never reloads.
constexpr uint32_t THUMB_GPU_SLOTS = 1024;

enum class ThumbScaleMode {
    Contain,  // Fit entire image inside the square cell (letterboxed/pillarboxed)
    Cover,    // Scale smallest dimension to fill the square cell and center-crop overflow
};

struct ThumbLayout {
    int cellSize = 216;
    int pageMargin = 1;       // 1px black border around the entire thumbnail screen
    int thumbGap = 1;         // 1px black line between all images
    int thumbInset = 0;       // 0px inset inside each tile
    int thumbBorder = 1;      // 1px selection line around the selected image
    float selectionColor[3] = {1.0f, 1.0f, 1.0f};
    ThumbScaleMode scaleMode = ThumbScaleMode::Cover;
    int scrollbarWidth = 8;
    int scrollbarPad = 4;

    int scrollbarSpace() const { return scrollbarWidth + scrollbarPad * 2; }
};

// Context menu command IDs.
constexpr UINT CMD_COPY_FILENAME = 1001;
constexpr UINT CMD_COPY_PATH = 1002;
constexpr UINT CMD_COPY_IMAGE = 1003;
constexpr UINT CMD_OPEN_FOLDER = 1004;
constexpr UINT CMD_THUMBNAILS = 1005;
constexpr UINT CMD_SORT_LAST_MODIFIED = 1006;
constexpr UINT CMD_SORT_NAME = 1007;
constexpr UINT CMD_TOGGLE_FAVORITE = 1008;
constexpr UINT CMD_MOVE_FAVORITES = 1009;
constexpr UINT CMD_IMAGE_INFO = 1010;
constexpr UINT CMD_DELETE = 1011;
constexpr UINT CMD_PREV_FAVORITE = 1012;
constexpr UINT CMD_NEXT_FAVORITE = 1013;
constexpr UINT CMD_SIZE_FIT80 = 1014;
constexpr UINT CMD_SIZE_FULLSCREEN = 1015;
constexpr UINT CMD_SIZE_ACTUAL = 1016;
constexpr UINT CMD_QUIT = 1017;
constexpr UINT CMD_BLACK_BACKGROUND = 1018;
constexpr UINT CMD_PARENT_FOLDER = 1019;
constexpr UINT CMD_CHECK_DUPLICATES = 1020;

enum class ViewSizeMode {
    Fit80,       // Scale up or down maintaining aspect ratio to fill 80% of monitor (default)
    Fullscreen,  // Monitor-sized borderless fullscreen'ish mode with transparent margins
    Actual,      // Normal 1:1 pixel size (clamped to monitor if larger)
};

constexpr wchar_t OWNER_WINDOW_CLASS[] = L"epsydo_owner_window";
constexpr wchar_t METADATA_WINDOW_CLASS[] = L"epsydo_metadata_window";
constexpr wchar_t MOVE_PROGRESS_WINDOW_CLASS[] = L"epsydo_move_progress_window";
constexpr int ID_MOVE_PROGRESS_LABEL = 2001;
constexpr int ID_MOVE_PROGRESS_BAR = 2002;
constexpr int ID_MOVE_PROGRESS_CANCEL = 2003;
constexpr WORD IDI_APP_ICON = 101;
constexpr auto CURSOR_HIDE_DELAY = std::chrono::seconds(3);

bool hasInheritedStderr = false;
std::mutex logMutex;
std::atomic_flag fatalReported = ATOMIC_FLAG_INIT;

std::filesystem::path epsydoLogDir() {
    std::filesystem::path home;
    if (const wchar_t* profile = _wgetenv(L"USERPROFILE"); profile != nullptr && *profile != L'\0') {
        home = std::filesystem::path(profile);
    } else {
        const wchar_t* drive = _wgetenv(L"HOMEDRIVE");
        const wchar_t* path = _wgetenv(L"HOMEPATH");
        if (drive != nullptr && path != nullptr) {
            home = std::filesystem::path(std::wstring(drive) + std::wstring(path));
        } else {
            std::error_code ec;
            home = std::filesystem::temp_directory_path(ec);
        }
    }
    const std::filesystem::path dir = home / L".epsydo" / L"log";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

std::filesystem::path epsydoLogPath() {
    return epsydoLogDir() / LOG_FILENAME;
}

std::filesystem::path epsydoStderrLogPath() {
    return epsydoLogDir() / STDERR_LOG_FILENAME;
}

void log(const std::string& line) {
    const std::lock_guard<std::mutex> lock(logMutex);
    static std::ofstream file(epsydoLogPath(), std::ios::trunc);
    if (file) {
        file << line << std::endl;
    }
}

std::string normalizeToCrlf(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 16);
    for (size_t i = 0; i < text.size(); i++) {
        if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r')) {
            out.push_back('\r');
        }
        out.push_back(text[i]);
    }
    return out;
}

bool writeToConsole(const std::string& text) {
    const std::string crlfText = normalizeToCrlf(text);
    if (hasInheritedStderr) {
        HANDLE handle = GetStdHandle(STD_ERROR_HANDLE);
        if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            if (WriteFile(handle, crlfText.data(), static_cast<DWORD>(crlfText.size()), &written, nullptr) && written > 0) {
                return true;
            }
        }
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        bool wrote = false;
        HWND consoleWnd = GetConsoleWindow();
        if (consoleWnd != nullptr && IsWindowVisible(consoleWnd)) {
            HANDLE console = CreateFileA("CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (console != INVALID_HANDLE_VALUE) {
                DWORD written = 0;
                wrote = WriteFile(console, crlfText.data(), static_cast<DWORD>(crlfText.size()), &written, nullptr) != 0
                        && written > 0;
                CloseHandle(console);
            }
        }
        FreeConsole();
        return wrote;
    }
    return false;
}

std::string readCapturedStderr() {
    if (hasInheritedStderr) return "";
    std::fflush(stderr);
    std::ifstream in(epsydoStderrLogPath());
    if (!in) return "";
    std::ostringstream buffer;
    buffer << in.rdbuf();
    std::string text = buffer.str();
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
    return text;
}

void reportFatalException(const char* rawMessage) {
    if (fatalReported.test_and_set()) return;
    std::string message = (rawMessage != nullptr && *rawMessage != '\0') ? rawMessage : "";
    if (message.empty()) message = readCapturedStderr();
    if (message.empty()) message = "Fatal error";
    log("Stopped: " + message);
    const bool wroteConsole = writeToConsole("\nepsydo stopped:\n" + message + "\n");
    if (!wroteConsole) {
        MessageBoxA(nullptr, message.c_str(), "epsydo stopped", MB_OK | MB_ICONERROR | MB_TOPMOST);
    }
}

void onFilamentPanic(void*, const utils::Panic& panic) {
    reportFatalException(panic.what());
    std::_Exit(1);
}

void onTerminate() {
    const std::exception_ptr current = std::current_exception();
    if (current) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& error) {
            reportFatalException(error.what());
            std::_Exit(1);
        } catch (...) {
        }
    }
    reportFatalException("Unhandled termination");
    std::_Exit(1);
}

void onAbortSignal(int) {
    reportFatalException(nullptr);
    std::_Exit(1);
}

LONG WINAPI onUnhandledException(EXCEPTION_POINTERS* info) {
    std::string message = readCapturedStderr();
    if (message.empty()) {
        char code[64];
        const unsigned long exceptionCode = info != nullptr && info->ExceptionRecord != nullptr
                ? info->ExceptionRecord->ExceptionCode
                : 0UL;
        std::snprintf(code, sizeof code, "Unhandled Windows exception 0x%08lX", exceptionCode);
        message = code;
    }
    reportFatalException(message.c_str());
    std::_Exit(1);
}

struct CommandLineOptions {
    bool install = false;
    bool uninstall = false;
    std::filesystem::path imagePath;
};

void showUserMessage(const std::string& message, const bool isError) {
    const bool wroteConsole = writeToConsole(message + "\n");
    if (!wroteConsole) {
        MessageBoxA(nullptr, message.c_str(), isError ? "epsydo" : "epsydo",
                MB_OK | (isError ? MB_ICONERROR : MB_ICONINFORMATION) | MB_TOPMOST);
    }
}

std::filesystem::path stripTrailingSeparators(const std::filesystem::path& input) {
    std::wstring raw = input.wstring();
    while (raw.size() > 1 && (raw.back() == L'\\' || raw.back() == L'/')) {
        // Keep drive roots like "C:\" intact.
        if (raw.size() == 3 && raw[1] == L':') break;
        raw.pop_back();
    }
    return std::filesystem::path(raw);
}

struct StartupTarget {
    bool isDirectory = false;
    std::filesystem::path path;
    LoadedImage image;
    std::vector<std::filesystem::path> folderDirs;
    std::vector<std::filesystem::path> folderFiles;
};

CommandLineOptions parseCommandLine() {
    CommandLineOptions options;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) return options;
    for (int i = 1; i < argc; i++) {
        if (argv[i] == nullptr) continue;
        const std::wstring arg(argv[i]);
        if (arg == L"install") {
            options.install = true;
        } else if (arg == L"uninstall") {
            options.uninstall = true;
        } else if (options.imagePath.empty()) {
            options.imagePath = std::filesystem::path(arg);
        }
    }
    LocalFree(argv);
    return options;
}

bool copyTextToClipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return false;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem == nullptr) {
        CloseClipboard();
        return false;
    }
    if (void* dst = GlobalLock(mem)) {
        std::memcpy(dst, text.c_str(), bytes);
        GlobalUnlock(mem);
        if (SetClipboardData(CF_UNICODETEXT, mem) == nullptr) {
            GlobalFree(mem);
            CloseClipboard();
            return false;
        }
    } else {
        GlobalFree(mem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

bool copyImageToClipboard(HWND hwnd, const std::filesystem::path& filePath) {
    LoadedImage image = decodeImageFile(filePath);
    if (image.pixels == nullptr || image.width <= 0 || image.height <= 0) {
        log(image.error);
        return false;
    }

    const size_t pixelBytes = static_cast<size_t>(image.width) * static_cast<size_t>(image.height) * 4u;
    const size_t totalBytes = sizeof(BITMAPINFOHEADER) + pixelBytes;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, totalBytes);
    if (mem == nullptr) return false;

    auto* base = static_cast<uint8_t*>(GlobalLock(mem));
    if (base == nullptr) {
        GlobalFree(mem);
        return false;
    }

    BITMAPINFOHEADER header{};
    header.biSize = sizeof(BITMAPINFOHEADER);
    header.biWidth = image.width;
    header.biHeight = image.height;  // Bottom-up 32-bit BGRA DIB for maximum app compatibility.
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biCompression = BI_RGB;
    header.biSizeImage = static_cast<DWORD>(pixelBytes);
    std::memcpy(base, &header, sizeof(header));

    uint8_t* dstPixels = base + sizeof(header);
    const size_t rowBytes = static_cast<size_t>(image.width) * 4u;
    for (int y = 0; y < image.height; y++) {
        const uint8_t* srcRow = image.pixels + static_cast<size_t>(image.height - 1 - y) * rowBytes;
        uint8_t* dstRow = dstPixels + static_cast<size_t>(y) * rowBytes;
        for (int x = 0; x < image.width; x++) {
            const size_t o = static_cast<size_t>(x) * 4u;
            dstRow[o + 0] = srcRow[o + 2];  // B
            dstRow[o + 1] = srcRow[o + 1];  // G
            dstRow[o + 2] = srcRow[o + 0];  // R
            dstRow[o + 3] = srcRow[o + 3];  // A
        }
    }
    GlobalUnlock(mem);

    if (!OpenClipboard(hwnd)) {
        GlobalFree(mem);
        return false;
    }
    EmptyClipboard();
    if (SetClipboardData(CF_DIB, mem) == nullptr) {
        GlobalFree(mem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

void openFolderSelectingFile(const std::filesystem::path& filePath) {
    if (filePath.empty()) return;
    const std::filesystem::path full = resolveFullPath(filePath);
    const std::wstring args = L"/select,\"" + full.wstring() + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

std::optional<std::filesystem::path> pickDestinationFolderDialog(HWND ownerHwnd) {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool shouldUninit = SUCCEEDED(comHr);
    if (FAILED(comHr) && comHr != RPC_E_CHANGED_MODE) {
        return std::nullopt;
    }

    std::optional<std::filesystem::path> selected;
    IFileOpenDialog* dialog = nullptr;
    const HRESULT hr = CoCreateInstance(
            CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
            IID_IFileOpenDialog, reinterpret_cast<void**>(&dialog));
    if (SUCCEEDED(hr) && dialog != nullptr) {
        DWORD options = 0;
        if (SUCCEEDED(dialog->GetOptions(&options))) {
            dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        }
        dialog->SetTitle(L"Move Favorites");
        dialog->SetOkButtonLabel(L"Move");

        if (SUCCEEDED(dialog->Show(ownerHwnd))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(dialog->GetResult(&item)) && item != nullptr) {
                PWSTR folderPath = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &folderPath)) && folderPath != nullptr) {
                    selected = std::filesystem::path(folderPath);
                    CoTaskMemFree(folderPath);
                }
                item->Release();
            }
        }
        dialog->Release();
    }

    if (shouldUninit) {
        CoUninitialize();
    }
    return selected;
}

enum class MoveFileOutcome {
    Moved,
    Missing,
    Cancelled,
    Failed,
};

struct MoveProgressContext {
    std::atomic<bool>* cancelRequested = nullptr;
    std::atomic<int>* currentFileSubProgress = nullptr;
};

DWORD CALLBACK moveFileProgressCallback(
        LARGE_INTEGER totalFileSize,
        LARGE_INTEGER totalBytesTransferred,
        LARGE_INTEGER,
        LARGE_INTEGER,
        DWORD,
        DWORD,
        HANDLE,
        HANDLE,
        LPVOID lpData) {
    auto* ctx = static_cast<MoveProgressContext*>(lpData);
    if (ctx != nullptr) {
        if (ctx->cancelRequested != nullptr && ctx->cancelRequested->load(std::memory_order_relaxed)) {
            return PROGRESS_CANCEL;
        }
        if (ctx->currentFileSubProgress != nullptr && totalFileSize.QuadPart > 0) {
            const double frac = std::clamp(
                    static_cast<double>(totalBytesTransferred.QuadPart) /
                    static_cast<double>(totalFileSize.QuadPart),
                    0.0, 1.0);
            ctx->currentFileSubProgress->store(static_cast<int>(std::lround(frac * 1000.0)), std::memory_order_relaxed);
        }
    }
    return PROGRESS_CONTINUE;
}

MoveFileOutcome moveFilePreservingTimestamps(
        const std::filesystem::path& src,
        const std::filesystem::path& destDir,
        std::filesystem::path& finalDest,
        std::string& errorOut,
        MoveProgressContext* progressCtx = nullptr) {
    if (progressCtx != nullptr && progressCtx->cancelRequested != nullptr &&
        progressCtx->cancelRequested->load(std::memory_order_relaxed)) {
        return MoveFileOutcome::Cancelled;
    }

    std::error_code ec;
    if (!std::filesystem::exists(src, ec) || ec) {
        return MoveFileOutcome::Missing;
    }

    WIN32_FILE_ATTRIBUTE_DATA attr{};
    const bool hasTimes = GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &attr) != 0;

    std::filesystem::path candidate = destDir / src.filename();
    if (std::filesystem::exists(candidate, ec) && !ec) {
        std::error_code eqEc;
        if (std::filesystem::equivalent(src, candidate, eqEc) && !eqEc) {
            finalDest = src;
            return MoveFileOutcome::Moved;
        }
        const std::wstring stem = src.stem().wstring();
        const std::wstring ext = src.extension().wstring();
        for (int suffix = 1; suffix < 100000; suffix++) {
            std::filesystem::path next = destDir / (stem + L" (" + std::to_wstring(suffix) + L")" + ext);
            std::error_code nextEc;
            if (!std::filesystem::exists(next, nextEc) && !nextEc) {
                candidate = std::move(next);
                break;
            }
        }
    }

    if (progressCtx != nullptr && progressCtx->currentFileSubProgress != nullptr) {
        progressCtx->currentFileSubProgress->store(0, std::memory_order_relaxed);
    }

    const BOOL ok = MoveFileWithProgressW(
            src.c_str(),
            candidate.c_str(),
            progressCtx != nullptr ? moveFileProgressCallback : nullptr,
            progressCtx,
            MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH);
    if (!ok) {
        const DWORD err = GetLastError();
        if (err == ERROR_REQUEST_ABORTED ||
            (progressCtx != nullptr && progressCtx->cancelRequested != nullptr &&
             progressCtx->cancelRequested->load(std::memory_order_relaxed))) {
            return MoveFileOutcome::Cancelled;
        }
        errorOut = "MoveFileWithProgressW failed (" + std::to_string(err) + ") for " + utf8FromPath(src);
        return MoveFileOutcome::Failed;
    }

    // Explicitly restore original timestamps so cross-volume moves preserve Last Modified identically.
    if (hasTimes) {
        HANDLE hFile = CreateFileW(
                candidate.c_str(),
                FILE_WRITE_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            SetFileTime(hFile, &attr.ftCreationTime, &attr.ftLastAccessTime, &attr.ftLastWriteTime);
            CloseHandle(hFile);
        }
    }

    if (progressCtx != nullptr && progressCtx->currentFileSubProgress != nullptr) {
        progressCtx->currentFileSubProgress->store(1000, std::memory_order_relaxed);
    }
    finalDest = std::move(candidate);
    return MoveFileOutcome::Moved;
}

std::vector<uint8_t> renderEmptyFolderCardRgba(const int width, const int height) {
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0);
    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    if (screenDc != nullptr) ReleaseDC(nullptr, screenDc);
    if (memDc == nullptr) return rgba;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;  // Top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* dibBits = nullptr;
    HBITMAP bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
    if (bmp == nullptr || dibBits == nullptr) {
        if (bmp != nullptr) DeleteObject(bmp);
        DeleteDC(memDc);
        return rgba;
    }

    HGDIOBJ oldBmp = SelectObject(memDc, bmp);
    RECT fullRect{0, 0, width, height};
    HBRUSH bgBrush = CreateSolidBrush(RGB(20, 20, 22));
    FillRect(memDc, &fullRect, bgBrush);
    DeleteObject(bgBrush);

    HBRUSH borderBrush = CreateSolidBrush(RGB(52, 54, 60));
    FrameRect(memDc, &fullRect, borderBrush);
    DeleteObject(borderBrush);

    SetBkMode(memDc, TRANSPARENT);

    HFONT titleFont = CreateFontW(
            -26, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    HFONT subFont = CreateFontW(
            -15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    HGDIOBJ oldFont = titleFont != nullptr ? SelectObject(memDc, titleFont) : nullptr;
    SetTextColor(memDc, RGB(236, 239, 244));
    RECT titleRect{24, height / 2 - 36, width - 24, height / 2 + 2};
    DrawTextW(memDc, L"No images in this folder", -1, &titleRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    if (subFont != nullptr) SelectObject(memDc, subFont);
    SetTextColor(memDc, RGB(152, 158, 168));
    RECT subRect{24, height / 2 + 8, width - 24, height / 2 + 40};
    DrawTextW(memDc, L"Drop an image or folder, press Backspace to go up, or Q to close",
            -1, &subRect, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    if (oldFont != nullptr) SelectObject(memDc, oldFont);
    if (titleFont != nullptr) DeleteObject(titleFont);
    if (subFont != nullptr) DeleteObject(subFont);
    SelectObject(memDc, oldBmp);

    const auto* src = static_cast<const uint8_t*>(dibBits);
    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    for (size_t i = 0; i < pixelCount; i++) {
        rgba[i * 4 + 0] = src[i * 4 + 2];
        rgba[i * 4 + 1] = src[i * 4 + 1];
        rgba[i * 4 + 2] = src[i * 4 + 0];
        rgba[i * 4 + 3] = 255;
    }

    DeleteObject(bmp);
    DeleteDC(memDc);
    return rgba;
}

bool pathsEqual(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    return FavoritesStore::normalizeKey(a) == FavoritesStore::normalizeKey(b);
}

#ifndef FOFX_RECYCLEONDELETE
#define FOFX_RECYCLEONDELETE 0x00080000
#endif

bool recycleFileToBin(HWND ownerHwnd, const std::filesystem::path& filePath, std::string& errorOut) {
    if (filePath.empty()) return false;
    const std::filesystem::path full = resolveFullPath(filePath);
    std::error_code ec;
    if (!std::filesystem::exists(full, ec) || ec) {
        return true;
    }

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool shouldUninit = SUCCEEDED(comHr);
    if (FAILED(comHr) && comHr != RPC_E_CHANGED_MODE) {
        errorOut = "CoInitializeEx failed while recycling file";
        return false;
    }

    bool recycled = false;
    IFileOperation* op = nullptr;
    HRESULT hr = CoCreateInstance(
            CLSID_FileOperation, nullptr, CLSCTX_ALL,
            IID_IFileOperation, reinterpret_cast<void**>(&op));
    if (SUCCEEDED(hr) && op != nullptr) {
        op->SetOwnerWindow(ownerHwnd);
        op->SetOperationFlags(
                FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI);

        IShellItem* item = nullptr;
        hr = SHCreateItemFromParsingName(full.c_str(), nullptr, IID_IShellItem, reinterpret_cast<void**>(&item));
        if (SUCCEEDED(hr) && item != nullptr) {
            hr = op->DeleteItem(item, nullptr);
            if (SUCCEEDED(hr)) {
                hr = op->PerformOperations();
                BOOL aborted = FALSE;
                op->GetAnyOperationsAborted(&aborted);
                if (SUCCEEDED(hr) && !aborted) {
                    std::error_code checkEc;
                    recycled = !std::filesystem::exists(full, checkEc);
                }
            }
            item->Release();
        }
        op->Release();
    }

    if (shouldUninit) {
        CoUninitialize();
    }
    if (!recycled) {
        errorOut = "Could not move file to Recycle Bin: " + utf8FromPath(full);
    }
    return recycled;
}

std::optional<std::array<uint8_t, 32>> computeFileSha256(
        const std::filesystem::path& filePath,
        const std::atomic<bool>* cancelFlag = nullptr,
        std::atomic<int>* subProgress = nullptr) {
    HANDLE hFile = CreateFileW(
            filePath.c_str(),
            GENERIC_READ,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return std::nullopt;

    LARGE_INTEGER fileSize{};
    GetFileSizeEx(hFile, &fileSize);

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    std::optional<std::array<uint8_t, 32>> digest;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        DWORD objLen = 0;
        DWORD cbData = 0;
        if (BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&objLen),
                              sizeof(objLen), &cbData, 0) == 0 && objLen > 0) {
            std::vector<uint8_t> hashObj(objLen);
            if (BCryptCreateHash(hAlg, &hHash, hashObj.data(), objLen, nullptr, 0, 0) == 0) {
                std::vector<uint8_t> buf(256u * 1024u);
                uint64_t totalRead = 0;
                bool ok = true;
                for (;;) {
                    if (cancelFlag != nullptr && cancelFlag->load(std::memory_order_relaxed)) {
                        ok = false;
                        break;
                    }
                    DWORD bytesRead = 0;
                    if (!ReadFile(hFile, buf.data(), static_cast<DWORD>(buf.size()), &bytesRead, nullptr)) {
                        ok = false;
                        break;
                    }
                    if (bytesRead == 0) break;
                    if (BCryptHashData(hHash, buf.data(), bytesRead, 0) != 0) {
                        ok = false;
                        break;
                    }
                    totalRead += bytesRead;
                    if (subProgress != nullptr && fileSize.QuadPart > 0) {
                        const double frac = std::clamp(
                                static_cast<double>(totalRead) / static_cast<double>(fileSize.QuadPart),
                                0.0, 1.0);
                        subProgress->store(static_cast<int>(std::lround(frac * 1000.0)), std::memory_order_relaxed);
                    }
                }
                if (ok) {
                    std::array<uint8_t, 32> out{};
                    if (BCryptFinishHash(hHash, out.data(), static_cast<DWORD>(out.size()), 0) == 0) {
                        digest = out;
                    }
                }
                BCryptDestroyHash(hHash);
            }
        }
        BCryptCloseAlgorithmProvider(hAlg, 0);
    }

    CloseHandle(hFile);
    return digest;
}

std::wstring formatBytesWide(const uint64_t bytes) {
    char buf[64];
    const double b = static_cast<double>(bytes);
    if (bytes >= 1024ull * 1024ull * 1024ull) {
        std::snprintf(buf, sizeof buf, "%.2f GB", b / (1024.0 * 1024.0 * 1024.0));
    } else if (bytes >= 1024ull * 1024ull) {
        std::snprintf(buf, sizeof buf, "%.2f MB", b / (1024.0 * 1024.0));
    } else if (bytes >= 1024ull) {
        std::snprintf(buf, sizeof buf, "%.1f KB", b / 1024.0);
    } else {
        std::snprintf(buf, sizeof buf, "%llu bytes", static_cast<unsigned long long>(bytes));
    }
    const std::string s(buf);
    return std::wstring(s.begin(), s.end());
}

struct MonitorBounds {
    int x = 0;
    int y = 0;
    int width = 1920;
    int height = 1080;
};

MonitorBounds boundsOfMonitor(GLFWmonitor* monitor) {
    MonitorBounds bounds;
    if (monitor == nullptr) return bounds;
    glfwGetMonitorPos(monitor, &bounds.x, &bounds.y);
    if (const GLFWvidmode* mode = glfwGetVideoMode(monitor)) {
        bounds.width = mode->width;
        bounds.height = mode->height;
    }
    return bounds;
}

MonitorBounds monitorForWindow(GLFWwindow* window) {
    if (window != nullptr) {
        int wx = 0, wy = 0, ww = 0, wh = 0;
        glfwGetWindowPos(window, &wx, &wy);
        glfwGetWindowSize(window, &ww, &wh);
        const int cx = wx + ww / 2;
        const int cy = wy + wh / 2;

        int count = 0;
        GLFWmonitor** monitors = glfwGetMonitors(&count);
        for (int i = 0; i < count; i++) {
            const MonitorBounds bounds = boundsOfMonitor(monitors[i]);
            if (cx >= bounds.x && cx < bounds.x + bounds.width &&
                cy >= bounds.y && cy < bounds.y + bounds.height) {
                return bounds;
            }
        }
    }
    return boundsOfMonitor(glfwGetPrimaryMonitor());
}

struct WindowRect {
    int x = 0;
    int y = 0;
    int width = DEFAULT_WINDOW_WIDTH;
    int height = DEFAULT_WINDOW_HEIGHT;
};

// Sizes a window to contentWidth x contentHeight (clamped to 80% if larger), centered on monitor.
WindowRect centeredWindowRect(const int contentWidth, const int contentHeight, const MonitorBounds& monitor) {
    int targetWidth = contentWidth;
    int targetHeight = contentHeight;
    if (contentWidth > monitor.width || contentHeight > monitor.height) {
        const double maxWidth = monitor.width * MAX_FIT_SCREEN_FRACTION;
        const double maxHeight = monitor.height * MAX_FIT_SCREEN_FRACTION;
        const double scale = std::min(maxWidth / contentWidth, maxHeight / contentHeight);
        targetWidth = static_cast<int>(std::lround(contentWidth * scale));
        targetHeight = static_cast<int>(std::lround(contentHeight * scale));
    }
    targetWidth = std::max(MIN_WINDOW_SIZE, targetWidth);
    targetHeight = std::max(MIN_WINDOW_SIZE, targetHeight);

    WindowRect rect;
    rect.width = targetWidth;
    rect.height = targetHeight;
    rect.x = monitor.x + (monitor.width - rect.width) / 2;
    rect.y = monitor.y + (monitor.height - rect.height) / 2;
    return rect;
}

// Sizes the image window according to ViewSizeMode:
//   Fit80  - scales up or down preserving aspect ratio to fill 80% of the monitor
//   Actual - 1:1 native pixel size (scaled down only if larger than the monitor)
WindowRect windowRectForImage(
        const int contentWidth, const int contentHeight,
        const MonitorBounds& monitor, const ViewSizeMode mode) {
    const int safeW = std::max(1, contentWidth);
    const int safeH = std::max(1, contentHeight);
    int targetWidth = safeW;
    int targetHeight = safeH;

    if (mode == ViewSizeMode::Fit80) {
        const double maxWidth = monitor.width * MAX_FIT_SCREEN_FRACTION;
        const double maxHeight = monitor.height * MAX_FIT_SCREEN_FRACTION;
        const double scale = std::min(maxWidth / safeW, maxHeight / safeH);
        targetWidth = static_cast<int>(std::lround(safeW * scale));
        targetHeight = static_cast<int>(std::lround(safeH * scale));
    } else if (safeW > monitor.width || safeH > monitor.height) {
        const double scale = std::min(
                static_cast<double>(monitor.width) / safeW,
                static_cast<double>(monitor.height) / safeH);
        targetWidth = static_cast<int>(std::lround(safeW * scale));
        targetHeight = static_cast<int>(std::lround(safeH * scale));
    }

    targetWidth = std::max(MIN_WINDOW_SIZE, targetWidth);
    targetHeight = std::max(MIN_WINDOW_SIZE, targetHeight);

    WindowRect rect;
    rect.width = targetWidth;
    rect.height = targetHeight;
    rect.x = monitor.x + (monitor.width - rect.width) / 2;
    rect.y = monitor.y + (monitor.height - rect.height) / 2;
    return rect;
}

WindowRect centeredThumbWindowRect(
        const size_t itemCount, const MonitorBounds& monitor, const ThumbLayout& layout) {
    const int maxW = std::max(MIN_WINDOW_SIZE, static_cast<int>(std::lround(monitor.width * MAX_FIT_SCREEN_FRACTION)));
    const int maxH = std::max(MIN_WINDOW_SIZE, static_cast<int>(std::lround(monitor.height * MAX_FIT_SCREEN_FRACTION)));
    if (itemCount == 0) {
        return centeredWindowRect(DEFAULT_WINDOW_WIDTH, DEFAULT_WINDOW_HEIGHT, monitor);
    }

    const int stepX = std::max(1, layout.cellSize + layout.thumbGap);
    const int stepY = std::max(1, layout.cellSize + layout.thumbGap);
    const int maxCols = std::max(1, (maxW - 2 * layout.pageMargin + layout.thumbGap) / stepX);
    const int maxRows = std::max(1, (maxH - 2 * layout.pageMargin + layout.thumbGap) / stepY);
    const size_t maxCapacity = static_cast<size_t>(maxCols) * static_cast<size_t>(maxRows);

    if (itemCount > maxCapacity) {
        const int scrollCols = std::max(
                1, (maxW - 2 * layout.pageMargin - layout.scrollbarSpace() + layout.thumbGap) / stepX);
        WindowRect rect;
        rect.width = std::clamp(
                2 * layout.pageMargin + scrollCols * layout.cellSize + (scrollCols - 1) * layout.thumbGap + layout.scrollbarSpace(),
                MIN_WINDOW_SIZE, maxW);
        rect.height = std::clamp(
                2 * layout.pageMargin + maxRows * layout.cellSize + (maxRows - 1) * layout.thumbGap,
                MIN_WINDOW_SIZE, maxH);
        rect.x = monitor.x + (monitor.width - rect.width) / 2;
        rect.y = monitor.y + (monitor.height - rect.height) / 2;
        return rect;
    }

    // Pick a (cols, rows) grid that fits without scrolling, closely matches the monitor's aspect ratio,
    // and minimizes empty trailing slots.
    const double targetAspect = static_cast<double>(std::max(1, monitor.width))
            / static_cast<double>(std::max(1, monitor.height));
    const int upperCols = std::min(maxCols, static_cast<int>(itemCount));
    int bestCols = upperCols;
    int bestRows = 1;
    double bestScore = 1e9;

    for (int cols = 1; cols <= upperCols; cols++) {
        const int rows = static_cast<int>((itemCount + static_cast<size_t>(cols) - 1) / static_cast<size_t>(cols));
        if (rows > maxRows) continue;

        const int winW = 2 * layout.pageMargin + cols * layout.cellSize + (cols - 1) * layout.thumbGap;
        const int winH = 2 * layout.pageMargin + rows * layout.cellSize + (rows - 1) * layout.thumbGap;
        if (winW > maxW || winH > maxH) continue;

        const double aspect = static_cast<double>(winW) / static_cast<double>(winH);
        const double aspectPenalty = std::abs(std::log(aspect / targetAspect));
        const size_t capacity = static_cast<size_t>(cols) * static_cast<size_t>(rows);
        const double wastePenalty = static_cast<double>(capacity - itemCount) / static_cast<double>(capacity);
        const double score = aspectPenalty + 1.2 * wastePenalty;

        if (score < bestScore) {
            bestScore = score;
            bestCols = cols;
            bestRows = rows;
        }
    }

    WindowRect rect;
    rect.width = std::clamp(2 * layout.pageMargin + bestCols * layout.cellSize + (bestCols - 1) * layout.thumbGap,
            MIN_WINDOW_SIZE, maxW);
    rect.height = std::clamp(2 * layout.pageMargin + bestRows * layout.cellSize + (bestRows - 1) * layout.thumbGap,
            MIN_WINDOW_SIZE, maxH);
    rect.x = monitor.x + (monitor.width - rect.width) / 2;
    rect.y = monitor.y + (monitor.height - rect.height) / 2;
    return rect;
}

struct QuadVertex {
    float x, y, z;
    float u, v;
};

struct ThumbVertex {
    float x, y, z;
    float r, g, b, a;
    float u, v;
    float layer, textured;
};

template <typename T>
filament::backend::BufferDescriptor handedOver(std::vector<T> values) {
    auto* kept = new std::vector<T>(std::move(values));
    return {kept->data(), kept->size() * sizeof(T),
            [](void*, size_t, void* user) { delete static_cast<std::vector<T>*>(user); }, kept};
}

uint32_t mipLevelsFor(const int width, const int height) {
    uint32_t levels = 1;
    int extent = std::max(width, height);
    while (extent > 1) {
        extent >>= 1;
        levels++;
    }
    return levels;
}

struct PixelRect {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    int width() const { return right - left; }
    int height() const { return bottom - top; }
    bool valid() const { return right > left && bottom > top; }
    bool operator==(const PixelRect& other) const = default;
};

// Portable C++20 background prefetcher that keeps the immediate neighbor images (next/prev) decoded in memory
// so arrow-key switching skips CPU decompression latency.
class ImagePrefetcher {
public:
    ImagePrefetcher() = default;
    ~ImagePrefetcher() { stop(); }

    ImagePrefetcher(const ImagePrefetcher&) = delete;
    ImagePrefetcher& operator=(const ImagePrefetcher&) = delete;

    void start(FolderIndex& folderIndex) {
        folderIndex_ = &folderIndex;
        worker_ = std::thread([this]() { runLoop(); });
    }

    void requestNeighbors() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            generation_++;
        }
        cv_.notify_one();
    }

    std::optional<LoadedImage> take(const std::filesystem::path& path) {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = cache_.begin(); it != cache_.end(); ++it) {
            if (it->path == path) {
                LoadedImage image = std::move(it->image);
                cache_.erase(it);
                return image;
            }
        }
        return std::nullopt;
    }

    void stop() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            generation_++;
        }
        cv_.notify_all();
        if (worker_.joinable()) {
            worker_.join();
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        cache_.clear();
    }

private:
    struct CachedEntry {
        std::filesystem::path path;
        LoadedImage image;
    };

    void runLoop() {
        uint64_t seenGeneration = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this, seenGeneration]() {
                    return stopping_ || generation_ != seenGeneration;
                });
                if (stopping_) return;
                seenGeneration = generation_;
            }

            if (folderIndex_ == nullptr) continue;
            const std::vector<std::filesystem::path> targets = folderIndex_->neighborFiles();

            {
                const std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_) return;
                if (generation_ != seenGeneration) continue;
                for (auto it = cache_.begin(); it != cache_.end();) {
                    const bool keep = std::find(targets.begin(), targets.end(), it->path) != targets.end();
                    if (!keep) {
                        it = cache_.erase(it);
                    } else {
                        ++it;
                    }
                }
            }

            for (const std::filesystem::path& target : targets) {
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    if (stopping_) return;
                    if (generation_ != seenGeneration) break;
                    const bool alreadyCached = std::any_of(cache_.begin(), cache_.end(),
                            [&](const CachedEntry& entry) { return entry.path == target; });
                    if (alreadyCached) continue;
                }

                LoadedImage decoded = decodeImageFile(target);
                if (decoded.pixels == nullptr) continue;

                const std::lock_guard<std::mutex> lock(mutex_);
                if (stopping_ || generation_ != seenGeneration) {
                    if (stopping_) return;
                    break;
                }
                cache_.push_back({target, std::move(decoded)});
            }
        }
    }

    FolderIndex* folderIndex_ = nullptr;
    std::mutex mutex_;
    std::condition_variable cv_;
    uint64_t generation_ = 0;
    bool stopping_ = false;
    std::vector<CachedEntry> cache_;
    std::thread worker_;
};

struct ThumbGpuSlot {
    bool occupied = false;
    uint64_t folderGeneration = 0;
    size_t fileIndex = 0;
    int width = 0;
    int height = 0;
    uint64_t lastUsedTick = 0;
};

struct ThumbGridMetrics {
    int fbWidth = 1;
    int fbHeight = 1;
    int cols = 1;
    int rows = 0;
    int visibleRows = 1;
    int stepX = 1;
    int stepY = 1;
    int gridLeft = 0;
    double maxScrollY = 0.0;
};

struct WindowSlot {
    GLFWwindow* window = nullptr;
    HWND hwnd = nullptr;
    WNDPROC originalWndProc = nullptr;
    filament::SwapChain* swapChain = nullptr;
    filament::Renderer* renderer = nullptr;
    filament::View* view = nullptr;
    int viewportWidth = 0;
    int viewportHeight = 0;
    PixelRect clipRect;
};

struct ViewerApp {
    HWND ownerHwnd = nullptr;
    HICON appIconBig = nullptr;
    HICON appIconSmall = nullptr;
    std::wstring currentTitle = L"epsydo";
    std::filesystem::path currentFilePath;
    WindowSlot slots[2];
    int activeSlot = 0;

    filament::Engine* engine = nullptr;
    filament::Scene* scene = nullptr;
    filament::Camera* camera = nullptr;
    utils::Entity cameraEntity;

    // Single-image rendering resources.
    filament::Material* material = nullptr;
    filament::MaterialInstance* materialInstance = nullptr;
    filament::VertexBuffer* vertexBuffer = nullptr;
    filament::IndexBuffer* indexBuffer = nullptr;
    filament::Texture* imageTexture = nullptr;
    utils::Entity quadEntity;
    bool quadInScene = false;
    bool hasLoadedImage = false;
    bool showingEmptyMessage = false;

    // Thumbnail grid rendering resources (single draw call via SAMPLER_2D_ARRAY).
    filament::Material* thumbMaterial = nullptr;
    filament::MaterialInstance* thumbMaterialInstance = nullptr;
    filament::Texture* thumbArrayTexture = nullptr;
    filament::VertexBuffer* thumbVertexBuffer = nullptr;
    filament::IndexBuffer* thumbIndexBuffer = nullptr;
    uint32_t thumbVertexCapacity = 0;
    uint32_t thumbIndexCapacity = 0;
    utils::Entity thumbGridEntity;
    bool thumbGridInScene = false;
    bool thumbGridBuilt = false;

    // Favorite star overlay rendering resources (transparent SDF star rendered on top).
    filament::Material* starMaterial = nullptr;
    filament::MaterialInstance* starMaterialInstance = nullptr;
    filament::VertexBuffer* starVertexBuffer = nullptr;
    filament::IndexBuffer* starIndexBuffer = nullptr;
    uint32_t starVertexCapacity = 0;
    uint32_t starIndexCapacity = 0;
    utils::Entity starEntity;
    bool starBuilt = false;
    bool starInScene = false;
    bool starDirty = true;

    // Thumbnail mode state.
    ThumbLayout thumbLayout;
    bool thumbnailMode = false;
    bool thumbDragTracking = false;
    POINT thumbDragStart{};
    bool toggleThumbnailModeRequested = false;
    bool openSelectedThumbRequested = false;
    bool parentFolderRequested = false;
    bool cycleSortRequested = false;
    bool toggleFavoriteRequested = false;
    bool moveFavoritesRequested = false;
    bool toggleInfoRequested = false;
    bool deleteRequested = false;

    // Modeless system metadata window state.
    HWND infoHwnd = nullptr;
    HWND infoEditHwnd = nullptr;
    WNDPROC originalInfoEditProc = nullptr;
    HFONT infoFont = nullptr;
    RECT infoSavedRect{};
    bool hasInfoSavedRect = false;
    bool infoDarkMode = false;

    // Auto-hide cursor after 3s of stillness over the image.
    POINT lastCursorPos{};
    std::chrono::steady_clock::time_point lastCursorMoveTime{};
    bool cursorHidden = false;
    bool contextMenuOpen = false;

    // Active background Move Favorites transfer & progress dialog state.
    bool transferInProgress = false;
    std::atomic<bool> moveCancelRequested{false};
    HWND moveProgressHwnd = nullptr;
    HWND moveProgressLabel = nullptr;
    HWND moveProgressBar = nullptr;
    HWND moveProgressCancelBtn = nullptr;
    HFONT moveProgressFont = nullptr;
    bool thumbGridDirty = false;
    bool thumbQueueDirty = false;
    uint64_t thumbFolderGen = 0;
    uint64_t thumbLruTick = 0;
    std::vector<std::filesystem::path> thumbFiles;
    size_t thumbDirCount = 0;
    size_t thumbSelected = 0;
    double thumbScrollY = 0.0;
    std::array<ThumbGpuSlot, THUMB_GPU_SLOTS> thumbGpuSlots{};
    std::unordered_map<size_t, uint32_t> thumbFileToSlot;
    std::unordered_set<size_t> thumbFailedIndices;
    size_t lastClickedThumb = static_cast<size_t>(-1);
    std::chrono::steady_clock::time_point lastClickTime{};

    int imageWidth = 0;
    int imageHeight = 0;
    bool shown = false;
    bool needsRender = true;
    bool closeRequested = false;
    bool fullscreen = false;
    bool blackBackground = false;
    ViewSizeMode viewSizeMode = ViewSizeMode::Fit80;
    bool toggleFullscreenRequested = false;
    bool toggleBlackBackgroundRequested = false;
    bool exitFullscreenRequested = false;
    bool suppressResizeRender = false;
    int pendingStep = 0;
    int pendingFavStep = 0;
    int pendingThumbMoveX = 0;
    int pendingThumbMoveY = 0;
    int pendingThumbPage = 0;
    bool pendingThumbHome = false;
    bool pendingThumbEnd = false;
    double pendingThumbScrollDelta = 0.0;
    bool pendingContextMenu = false;
    POINT pendingContextMenuPos{};
    std::filesystem::path pendingDropPath;
    MonitorBounds fullscreenMonitor;
    FolderIndex folderIndex;
    FolderWatcher folderWatcher;
    ImagePrefetcher prefetcher;
    ThumbCache thumbCache;
    FavoritesStore favorites;

    WindowSlot& active() { return slots[activeSlot]; }
    const WindowSlot& active() const { return slots[activeSlot]; }
    WindowSlot& standby() { return slots[1 - activeSlot]; }
    GLFWwindow* activeWindow() const { return slots[activeSlot].window; }

    WindowSlot* findSlot(HWND hwnd) {
        for (WindowSlot& slot : slots) {
            if (slot.hwnd == hwnd) return &slot;
        }
        return nullptr;
    }

    bool isThumbDirectory(const size_t idx) const {
        return idx < thumbDirCount && idx < thumbFiles.size();
    }

    std::filesystem::path activeContextPath() const {
        if (showingEmptyMessage) return {};
        if (thumbnailMode) {
            if (thumbSelected < thumbFiles.size()) return thumbFiles[thumbSelected];
            return {};
        }
        return currentFilePath;
    }

    std::filesystem::path activeContextFilePath() const {
        if (showingEmptyMessage) return {};
        if (thumbnailMode) {
            if (thumbSelected < thumbFiles.size() && !isThumbDirectory(thumbSelected)) {
                return thumbFiles[thumbSelected];
            }
            return {};
        }
        return currentFilePath;
    }

    bool hasParentFolder() const {
        const std::filesystem::path curDir = activeFolderPath();
        if (curDir.empty()) return false;
        const std::filesystem::path parent = stripTrailingSeparators(curDir.parent_path());
        return !parent.empty() && !pathsEqual(parent, curDir);
    }

    void updateWindowTitle(const std::filesystem::path& filePath) {
        std::wstring title = L"epsydo";
        if (!filePath.empty()) {
            const std::wstring filename = resolveFullPath(filePath).filename().wstring();
            if (!filename.empty()) title = filename;
        }
        currentTitle = std::move(title);
        if (ownerHwnd != nullptr) {
            SetWindowTextW(ownerHwnd, currentTitle.c_str());
        }
        for (const WindowSlot& slot : slots) {
            if (slot.hwnd != nullptr) {
                SetWindowTextW(slot.hwnd, currentTitle.c_str());
            }
        }
        if (infoHwnd != nullptr) {
            refreshMetadataWindow();
        }
    }

    void resetCursorIdle(const bool unhide = true) {
        GetCursorPos(&lastCursorPos);
        lastCursorMoveTime = std::chrono::steady_clock::now();
        if (unhide && cursorHidden) {
            cursorHidden = false;
            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
            if (active().hwnd != nullptr) {
                PostMessageW(active().hwnd, WM_SETCURSOR,
                        reinterpret_cast<WPARAM>(active().hwnd), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
            }
        }
    }

    bool isPointOverImageBody(HWND hwnd, const POINT screenPt) const {
        if (hwnd == nullptr || WindowFromPoint(screenPt) != hwnd) return false;
        if (useMonitorBackdropWindow()) return true;
        RECT rc{};
        if (!GetWindowRect(hwnd, &rc)) return false;
        return screenPt.x >= rc.left + RESIZE_BORDER_PX &&
               screenPt.x < rc.right - RESIZE_BORDER_PX &&
               screenPt.y >= rc.top + RESIZE_BORDER_PX &&
               screenPt.y < rc.bottom - RESIZE_BORDER_PX;
    }

    void updateCursorAutoHide() {
        if (!shown || thumbnailMode || contextMenuOpen || active().hwnd == nullptr) {
            if (cursorHidden) {
                resetCursorIdle(true);
            }
            return;
        }
        POINT pt{};
        GetCursorPos(&pt);
        const auto now = std::chrono::steady_clock::now();
        if (pt.x != lastCursorPos.x || pt.y != lastCursorPos.y) {
            lastCursorPos = pt;
            lastCursorMoveTime = now;
            if (cursorHidden) {
                cursorHidden = false;
                HWND target = WindowFromPoint(pt);
                if (target != nullptr) {
                    PostMessageW(target, WM_SETCURSOR,
                            reinterpret_cast<WPARAM>(target), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
                }
            }
            return;
        }
        if (!isPointOverImageBody(active().hwnd, pt)) {
            if (cursorHidden) {
                cursorHidden = false;
            }
            lastCursorMoveTime = now;
            return;
        }
        if (!cursorHidden && (now - lastCursorMoveTime) >= CURSOR_HIDE_DELAY) {
            cursorHidden = true;
            SetCursor(nullptr);
            HWND target = WindowFromPoint(pt);
            if (target != nullptr) {
                PostMessageW(target, WM_SETCURSOR,
                        reinterpret_cast<WPARAM>(target), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
            }
        }
    }

    bool useMonitorBackdropWindow() const {
        return !thumbnailMode && !showingEmptyMessage && (fullscreen || blackBackground);
    }

    void applyBackgroundClearColors() {
        const bool pureBlack = !thumbnailMode && !showingEmptyMessage && blackBackground;
        if (materialInstance != nullptr) {
            materialInstance->setParameter("background",
                    pureBlack ? float3{0.0f, 0.0f, 0.0f} : float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
        }
        filament::Renderer::ClearOptions clear;
        clear.clearColor = pureBlack
                ? filament::math::float4{0.0f, 0.0f, 0.0f, 1.0f}
                : filament::math::float4{CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f};
        clear.clear = true;
        for (WindowSlot& slot : slots) {
            if (slot.renderer != nullptr) {
                slot.renderer->setClearOptions(clear);
            }
        }
    }

    void toggleBlackBackground() {
        if (thumbnailMode || showingEmptyMessage || activeWindow() == nullptr) return;
        if (!blackBackground && !fullscreen) {
            fullscreenMonitor = monitorForWindow(activeWindow());
        }
        blackBackground = !blackBackground;
        applyBackgroundClearColors();

        const MonitorBounds monitor = fullscreen ? fullscreenMonitor : fullscreenMonitor;
        if (blackBackground) {
            const WindowRect monRect{
                    monitor.x, monitor.y,
                    monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
            swapToStandby(monRect, std::nullopt);
        } else if (fullscreen) {
            const WindowRect monRect{
                    fullscreenMonitor.x, fullscreenMonitor.y,
                    fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
            swapToStandby(monRect, fittedImageRectInMonitor());
        } else {
            const int contentW = (hasLoadedImage && imageWidth > 0) ? imageWidth : DEFAULT_WINDOW_WIDTH;
            const int contentH = (hasLoadedImage && imageHeight > 0) ? imageHeight : DEFAULT_WINDOW_HEIGHT;
            const WindowRect rect = windowRectForImage(contentW, contentH, monitor, viewSizeMode);
            swapToStandby(rect, std::nullopt);
        }
        log(std::string("Black background: ") + (blackBackground ? "ON" : "OFF"));
    }

    void refreshMetadataWindow();
    void openMetadataWindow();
    void closeMetadataWindow();
    void toggleMetadataWindow() {
        if (infoHwnd != nullptr) {
            closeMetadataWindow();
        } else {
            openMetadataWindow();
        }
    }

    PixelRect fittedImageRectInMonitor() const {
        const int monW = std::max(1, fullscreenMonitor.width);
        const int monH = std::max(1, fullscreenMonitor.height);
        if (!hasLoadedImage || imageWidth <= 0 || imageHeight <= 0) {
            return {0, 0, monW, monH};
        }
        int fitW = imageWidth;
        int fitH = imageHeight;
        if (viewSizeMode == ViewSizeMode::Fullscreen) {
            const double scale = std::min(
                    static_cast<double>(monW) / static_cast<double>(imageWidth),
                    static_cast<double>(monH) / static_cast<double>(imageHeight));
            fitW = std::clamp(static_cast<int>(std::lround(imageWidth * scale)), 1, monW);
            fitH = std::clamp(static_cast<int>(std::lround(imageHeight * scale)), 1, monH);
        } else if (viewSizeMode == ViewSizeMode::Fit80) {
            const double scale = std::min(
                    (static_cast<double>(monW) * MAX_FIT_SCREEN_FRACTION) / static_cast<double>(imageWidth),
                    (static_cast<double>(monH) * MAX_FIT_SCREEN_FRACTION) / static_cast<double>(imageHeight));
            fitW = std::clamp(static_cast<int>(std::lround(imageWidth * scale)), 1, monW);
            fitH = std::clamp(static_cast<int>(std::lround(imageHeight * scale)), 1, monH);
        } else {
            if (imageWidth > monW || imageHeight > monH) {
                const double scale = std::min(
                        static_cast<double>(monW) / static_cast<double>(imageWidth),
                        static_cast<double>(monH) / static_cast<double>(imageHeight));
                fitW = std::clamp(static_cast<int>(std::lround(imageWidth * scale)), 1, monW);
                fitH = std::clamp(static_cast<int>(std::lround(imageHeight * scale)), 1, monH);
            } else {
                fitW = std::clamp(imageWidth, 1, monW);
                fitH = std::clamp(imageHeight, 1, monH);
            }
        }
        const int left = (monW - fitW) / 2;
        const int top = (monH - fitH) / 2;
        return {left, top, left + fitW, top + fitH};
    }

    static bool matchesWindowRect(HWND hwnd, const WindowRect& rect) {
        if (hwnd == nullptr) return false;
        RECT current{};
        if (!GetWindowRect(hwnd, &current)) return false;
        return current.left == rect.x && current.top == rect.y &&
               (current.right - current.left) == rect.width &&
               (current.bottom - current.top) == rect.height;
    }

    void applyWindowRegion(WindowSlot& slot, const PixelRect& rect, const bool redraw) {
        if (slot.hwnd == nullptr || !rect.valid()) return;
        if (slot.clipRect == rect) return;
        HRGN rgn = CreateRectRgn(rect.left, rect.top, rect.right, rect.bottom);
        if (rgn != nullptr) {
            if (SetWindowRgn(slot.hwnd, rgn, redraw ? TRUE : FALSE) == 0) {
                DeleteObject(rgn);
                return;
            }
            slot.clipRect = rect;
        }
    }

    void clearWindowRegion(WindowSlot& slot, const bool redraw) {
        if (slot.hwnd == nullptr || !slot.clipRect.valid()) return;
        SetWindowRgn(slot.hwnd, nullptr, redraw ? TRUE : FALSE);
        slot.clipRect = {};
    }

    bool moveAndResizeSlot(WindowSlot& slot, const WindowRect& rect, const bool isHidden) {
        if (slot.hwnd == nullptr) return false;
        if (matchesWindowRect(slot.hwnd, rect)) return false;
        UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS;
        if (isHidden) flags |= SWP_NOREDRAW;
        suppressResizeRender = true;
        SetWindowPos(slot.hwnd, nullptr, rect.x, rect.y, rect.width, rect.height, flags);
        suppressResizeRender = false;
        return true;
    }

    void setSceneMode(const bool showThumbnails) {
        if (showThumbnails) {
            if (quadInScene) {
                scene->remove(quadEntity);
                quadInScene = false;
            }
            if (thumbGridBuilt && !thumbGridInScene) {
                scene->addEntity(thumbGridEntity);
                thumbGridInScene = true;
            }
        } else {
            if (thumbGridInScene) {
                scene->remove(thumbGridEntity);
                thumbGridInScene = false;
            }
            if ((hasLoadedImage || showingEmptyMessage) && !quadInScene) {
                scene->addEntity(quadEntity);
                quadInScene = true;
            }
        }
    }

    ThumbGridMetrics computeThumbMetrics(const int fbWidth, const int fbHeight) const {
        auto layoutWithReserve = [&](const int rightReserve) {
            ThumbGridMetrics m;
            m.fbWidth = std::max(1, fbWidth);
            m.fbHeight = std::max(1, fbHeight);
            m.stepX = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
            m.stepY = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);

            const int usableW = std::max(thumbLayout.cellSize, m.fbWidth - 2 * thumbLayout.pageMargin - rightReserve);
            m.cols = std::max(1, (usableW + thumbLayout.thumbGap) / m.stepX);
            const int totalGridW = m.cols * thumbLayout.cellSize + (m.cols - 1) * thumbLayout.thumbGap;
            m.gridLeft = std::max(thumbLayout.pageMargin, (m.fbWidth - rightReserve - totalGridW) / 2);

            m.rows = thumbFiles.empty()
                    ? 0
                    : static_cast<int>((thumbFiles.size() + static_cast<size_t>(m.cols) - 1) / static_cast<size_t>(m.cols));
            m.visibleRows = std::max(1, (m.fbHeight - 2 * thumbLayout.pageMargin + thumbLayout.thumbGap) / m.stepY);

            const int contentH = m.rows == 0
                    ? m.fbHeight
                    : (2 * thumbLayout.pageMargin + m.rows * thumbLayout.cellSize + std::max(0, m.rows - 1) * thumbLayout.thumbGap);
            m.maxScrollY = std::max(0.0, static_cast<double>(contentH - m.fbHeight));
            return m;
        };

        ThumbGridMetrics noBar = layoutWithReserve(0);
        if (noBar.maxScrollY <= 0.0) {
            return noBar;
        }
        return layoutWithReserve(thumbLayout.scrollbarSpace());
    }

    int hitTestThumbnail(const int clientX, const int clientY) const {
        if (!thumbnailMode || thumbFiles.empty()) return -1;
        const int fbWidth = active().viewportWidth;
        const int fbHeight = active().viewportHeight;
        if (fbWidth <= 0 || fbHeight <= 0) return -1;

        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        const double contentY = static_cast<double>(clientY) + thumbScrollY;
        const int relX = clientX - m.gridLeft;
        const double relY = contentY - thumbLayout.pageMargin;
        if (relX < 0 || relY < 0.0) return -1;

        const int col = relX / m.stepX;
        const int row = static_cast<int>(relY) / m.stepY;
        if (col < 0 || col >= m.cols || row < 0 || row >= m.rows) return -1;

        const int inCellX = relX - col * m.stepX;
        const double inCellY = relY - static_cast<double>(row) * m.stepY;
        if (inCellX >= thumbLayout.cellSize || inCellY >= thumbLayout.cellSize) return -1;

        const size_t idx = static_cast<size_t>(row) * static_cast<size_t>(m.cols) + static_cast<size_t>(col);
        if (idx >= thumbFiles.size()) return -1;
        return static_cast<int>(idx);
    }

    void ensureThumbResourcesInitialized() {
        if (thumbArrayTexture != nullptr) return;

        thumbArrayTexture = filament::Texture::Builder()
                .width(ThumbCache::MAX_THUMB_DIM)
                .height(ThumbCache::MAX_THUMB_DIM)
                .depth(THUMB_GPU_SLOTS)
                .levels(1)
                .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
                .format(filament::Texture::InternalFormat::SRGB8_A8)
                .build(*engine);

        thumbMaterial = filament::Material::Builder()
                .package(THUMB_GRID_MATERIAL, sizeof(THUMB_GRID_MATERIAL))
                .build(*engine);
        thumbMaterialInstance = thumbMaterial->createInstance();
        thumbMaterialInstance->setParameter("background", float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
        filament::TextureSampler sampler(
                filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        thumbMaterialInstance->setParameter("thumbs", thumbArrayTexture, sampler);

        thumbGridEntity = utils::EntityManager::get().create();
        thumbCache.start();
    }

    void ensureSelectedThumbVisible(const int fbWidth, const int fbHeight) {
        if (thumbFiles.empty()) {
            thumbScrollY = 0.0;
            return;
        }
        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        thumbScrollY = std::clamp(thumbScrollY, 0.0, m.maxScrollY);

        const int selRow = static_cast<int>(thumbSelected / static_cast<size_t>(m.cols));
        const double tileTop = static_cast<double>(thumbLayout.pageMargin + selRow * m.stepY);
        const double tileBottom = tileTop + thumbLayout.cellSize;
        if (tileTop - thumbLayout.pageMargin < thumbScrollY) {
            thumbScrollY = std::max(0.0, tileTop - thumbLayout.pageMargin);
        } else if (tileBottom + thumbLayout.pageMargin > thumbScrollY + m.fbHeight) {
            thumbScrollY = std::min(m.maxScrollY, tileBottom + thumbLayout.pageMargin - m.fbHeight);
        }
    }

    void scheduleVisibleThumbnails(const int fbWidth, const int fbHeight) {
        if (thumbFiles.empty()) return;
        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        const int firstVisibleRow = std::clamp(
                static_cast<int>((thumbScrollY - thumbLayout.pageMargin) / m.stepY), 0, std::max(0, m.rows - 1));
        const int lastVisibleRow = std::clamp(
                static_cast<int>((thumbScrollY + m.fbHeight - thumbLayout.pageMargin) / m.stepY), 0, std::max(0, m.rows - 1));

        // Preload more than a full page ahead and behind so PgDn/PgUp lands on already-uploaded GPU tiles.
        const int lookaheadRows = std::max(4, m.visibleRows + 2);
        const int preFirstRow = std::max(0, firstVisibleRow - lookaheadRows);
        const int preLastRow = std::min(std::max(0, m.rows - 1), lastVisibleRow + lookaheadRows);

        std::vector<size_t> missingVisible;
        std::vector<size_t> missingLookahead;

        auto inspectRow = [&](const int row, const uint64_t tick, std::vector<size_t>& outMissing) {
            const size_t rowStart = static_cast<size_t>(row) * static_cast<size_t>(m.cols);
            const size_t rowEnd = std::min(thumbFiles.size(), rowStart + static_cast<size_t>(m.cols));
            for (size_t idx = rowStart; idx < rowEnd; idx++) {
                if (const auto it = thumbFileToSlot.find(idx); it != thumbFileToSlot.end()) {
                    thumbGpuSlots[it->second].lastUsedTick = tick;
                    continue;
                }
                if (thumbFailedIndices.find(idx) != thumbFailedIndices.end()) continue;
                outMissing.push_back(idx);
            }
        };

        // Touch lookahead rows with an earlier tick, then visible rows with the newest tick so LRU
        // eviction always preserves the visible page first, then adjacent pages.
        const uint64_t lookaheadTick = ++thumbLruTick;
        for (int dist = 1; dist <= lookaheadRows; dist++) {
            const int belowRow = lastVisibleRow + dist;
            if (belowRow <= preLastRow) {
                inspectRow(belowRow, lookaheadTick, missingLookahead);
            }
            const int aboveRow = firstVisibleRow - dist;
            if (aboveRow >= preFirstRow) {
                inspectRow(aboveRow, lookaheadTick, missingLookahead);
            }
        }

        const uint64_t visibleTick = ++thumbLruTick;
        for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
            inspectRow(row, visibleTick, missingVisible);
        }

        missingVisible.insert(missingVisible.end(), missingLookahead.begin(), missingLookahead.end());
        thumbCache.setPriorityQueue(thumbFolderGen, missingVisible);
        thumbQueueDirty = false;
    }

    bool pollAndUploadCompletedThumbs() {
        if (!thumbnailMode || thumbArrayTexture == nullptr) return false;
        std::vector<CompletedThumb> ready;
        ready.reserve(64);
        if (thumbCache.pollCompleted(ready, 64) == 0) return false;

        bool changed = false;
        for (CompletedThumb& done : ready) {
            if (done.folderGeneration != thumbFolderGen) continue;
            if (done.failed || done.rgba.empty() || done.width <= 0 || done.height <= 0) {
                thumbFailedIndices.insert(done.fileIndex);
                changed = true;
                continue;
            }

            uint32_t slotIdx = 0;
            if (const auto existing = thumbFileToSlot.find(done.fileIndex); existing != thumbFileToSlot.end()) {
                slotIdx = existing->second;
            } else {
                bool foundFree = false;
                uint64_t oldestTick = UINT64_MAX;
                uint32_t oldestSlot = 0;
                for (uint32_t i = 0; i < THUMB_GPU_SLOTS; i++) {
                    if (!thumbGpuSlots[i].occupied || thumbGpuSlots[i].folderGeneration != thumbFolderGen) {
                        slotIdx = i;
                        foundFree = true;
                        break;
                    }
                    if (thumbGpuSlots[i].lastUsedTick < oldestTick) {
                        oldestTick = thumbGpuSlots[i].lastUsedTick;
                        oldestSlot = i;
                    }
                }
                if (!foundFree) {
                    slotIdx = oldestSlot;
                    thumbFileToSlot.erase(thumbGpuSlots[slotIdx].fileIndex);
                }
            }

            thumbLruTick++;
            ThumbGpuSlot& gpuSlot = thumbGpuSlots[slotIdx];
            gpuSlot.occupied = true;
            gpuSlot.folderGeneration = thumbFolderGen;
            gpuSlot.fileIndex = done.fileIndex;
            gpuSlot.width = done.width;
            gpuSlot.height = done.height;
            gpuSlot.lastUsedTick = thumbLruTick;
            thumbFileToSlot[done.fileIndex] = slotIdx;

            auto* kept = new std::vector<uint8_t>(std::move(done.rgba));
            filament::Texture::PixelBufferDescriptor buffer(
                    kept->data(),
                    kept->size(),
                    filament::Texture::Format::RGBA,
                    filament::Texture::Type::UBYTE,
                    [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
                    kept);
            thumbArrayTexture->setImage(*engine, 0,
                    0, 0, slotIdx,
                    static_cast<uint32_t>(done.width), static_cast<uint32_t>(done.height), 1,
                    std::move(buffer));
            changed = true;
        }
        return changed;
    }

    void rebuildThumbGridMesh(const int fbWidth, const int fbHeight) {
        if (thumbArrayTexture == nullptr) return;
        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        thumbScrollY = std::clamp(thumbScrollY, 0.0, m.maxScrollY);

        std::vector<ThumbVertex> vertices;
        std::vector<uint32_t> indices;

        const auto appendQuad = [&](
                const float x0, const float y0, const float x1, const float y1,
                const float r, const float g, const float b,
                const float u0, const float v0, const float u1, const float v1,
                const float layer, const float textured) {
            const float ndcX0 = (x0 / static_cast<float>(m.fbWidth)) * 2.0f - 1.0f;
            const float ndcX1 = (x1 / static_cast<float>(m.fbWidth)) * 2.0f - 1.0f;
            const float ndcY0 = 1.0f - (y0 / static_cast<float>(m.fbHeight)) * 2.0f;
            const float ndcY1 = 1.0f - (y1 / static_cast<float>(m.fbHeight)) * 2.0f;

            const auto base = static_cast<uint32_t>(vertices.size());
            vertices.push_back({ndcX0, ndcY0, 0.0f, r, g, b, 1.0f, u0, v0, layer, textured});
            vertices.push_back({ndcX1, ndcY0, 0.0f, r, g, b, 1.0f, u1, v0, layer, textured});
            vertices.push_back({ndcX1, ndcY1, 0.0f, r, g, b, 1.0f, u1, v1, layer, textured});
            vertices.push_back({ndcX0, ndcY1, 0.0f, r, g, b, 1.0f, u0, v1, layer, textured});
            indices.push_back(base + 0);
            indices.push_back(base + 1);
            indices.push_back(base + 2);
            indices.push_back(base + 0);
            indices.push_back(base + 2);
            indices.push_back(base + 3);
        };

        // Pure black backdrop so 1px gaps between tiles and the outer screen border are true black.
        appendQuad(0.0f, 0.0f, static_cast<float>(m.fbWidth), static_cast<float>(m.fbHeight),
                0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);

        bool hasSelectedRect = false;
        float selX0 = 0.0f;
        float selY0 = 0.0f;
        float selX1 = 0.0f;
        float selY1 = 0.0f;

        if (!thumbFiles.empty()) {
            const int firstRow = std::clamp(
                    static_cast<int>((thumbScrollY - thumbLayout.pageMargin) / m.stepY), 0, std::max(0, m.rows - 1));
            const int lastRow = std::clamp(
                    static_cast<int>((thumbScrollY + m.fbHeight - thumbLayout.pageMargin) / m.stepY), 0, std::max(0, m.rows - 1));

            const float invAtlas = 1.0f / static_cast<float>(ThumbCache::MAX_THUMB_DIM);
            const int innerBox = std::max(1, thumbLayout.cellSize - 2 * thumbLayout.thumbInset);

            for (int row = firstRow; row <= lastRow; row++) {
                const float cellY = static_cast<float>(thumbLayout.pageMargin + row * m.stepY - thumbScrollY);
                const size_t rowStart = static_cast<size_t>(row) * static_cast<size_t>(m.cols);
                const size_t rowEnd = std::min(thumbFiles.size(), rowStart + static_cast<size_t>(m.cols));

                for (size_t idx = rowStart; idx < rowEnd; idx++) {
                    const int col = static_cast<int>(idx - rowStart);
                    const float cellX = static_cast<float>(m.gridLeft + col * m.stepX);

                    if (idx == thumbSelected) {
                        hasSelectedRect = true;
                        selX0 = cellX;
                        selY0 = cellY;
                        selX1 = cellX + static_cast<float>(thumbLayout.cellSize);
                        selY1 = cellY + static_cast<float>(thumbLayout.cellSize);
                    }

                    const bool failed = thumbFailedIndices.find(idx) != thumbFailedIndices.end();
                    const auto slotIt = thumbFileToSlot.find(idx);
                    const bool loaded = (slotIt != thumbFileToSlot.end());
                    if (!loaded || failed || thumbLayout.thumbInset > 0) {
                        const float cardR = failed ? 0.22f : 0.13f;
                        const float cardG = failed ? 0.11f : 0.14f;
                        const float cardB = failed ? 0.11f : 0.16f;
                        appendQuad(
                                cellX, cellY, cellX + thumbLayout.cellSize, cellY + thumbLayout.cellSize,
                                cardR, cardG, cardB,
                                0.0f, 0.0f, 0.0f, 0.0f,
                                0.0f, 0.0f);
                    }

                    if (loaded) {
                        const uint32_t layer = slotIt->second;
                        const ThumbGpuSlot& gpuSlot = thumbGpuSlots[layer];
                        if (gpuSlot.width > 0 && gpuSlot.height > 0) {
                            const float texW = static_cast<float>(gpuSlot.width);
                            const float texH = static_cast<float>(gpuSlot.height);
                            float drawX = 0.0f;
                            float drawY = 0.0f;
                            float drawW = 0.0f;
                            float drawH = 0.0f;
                            float u0 = 0.0f;
                            float v0 = 0.0f;
                            float u1 = 0.0f;
                            float v1 = 0.0f;

                            if (thumbLayout.scaleMode == ThumbScaleMode::Cover) {
                                // Center-crop to a square based on the shortest dimension so the tile fills completely
                                // without distorting the image's aspect ratio.
                                drawW = static_cast<float>(innerBox);
                                drawH = static_cast<float>(innerBox);
                                drawX = cellX + static_cast<float>(thumbLayout.thumbInset);
                                drawY = cellY + static_cast<float>(thumbLayout.thumbInset);

                                const float side = std::min(texW, texH);
                                const float cropX0 = (texW - side) * 0.5f;
                                const float cropY0 = (texH - side) * 0.5f;
                                const float maxU = std::max(0.5f, texW - 0.5f);
                                const float maxV = std::max(0.5f, texH - 0.5f);
                                u0 = std::clamp(cropX0, 0.5f, maxU) * invAtlas;
                                v0 = std::clamp(cropY0, 0.5f, maxV) * invAtlas;
                                u1 = std::clamp(cropX0 + side, 0.5f, maxU) * invAtlas;
                                v1 = std::clamp(cropY0 + side, 0.5f, maxV) * invAtlas;
                            } else {
                                const double scale = std::min(
                                        static_cast<double>(innerBox) / static_cast<double>(gpuSlot.width),
                                        static_cast<double>(innerBox) / static_cast<double>(gpuSlot.height));
                                drawW = static_cast<float>(gpuSlot.width * scale);
                                drawH = static_cast<float>(gpuSlot.height * scale);
                                drawX = cellX + (thumbLayout.cellSize - drawW) * 0.5f;
                                drawY = cellY + (thumbLayout.cellSize - drawH) * 0.5f;
                                u0 = 0.5f * invAtlas;
                                v0 = 0.5f * invAtlas;
                                u1 = (texW - 0.5f) * invAtlas;
                                v1 = (texH - 0.5f) * invAtlas;
                            }

                            appendQuad(
                                    drawX, drawY, drawX + drawW, drawY + drawH,
                                    1.0f, 1.0f, 1.0f,
                                    u0, v0, u1, v1,
                                    static_cast<float>(layer), 1.0f);
                        }
                    }
                }
            }
        }

        // Crisp black outer border around the entire thumbnail screen (never overlaps un-scrolled tiles
        // since pageMargin reserves this exact border thickness).
        if (thumbLayout.pageMargin > 0) {
            const float fw = static_cast<float>(m.fbWidth);
            const float fh = static_cast<float>(m.fbHeight);
            const float pm = static_cast<float>(thumbLayout.pageMargin);
            appendQuad(0.0f, 0.0f, fw, pm, 0.0f, 0.0f, 0.0f, 0, 0, 0, 0, 0, 0);
            appendQuad(0.0f, fh - pm, fw, fh, 0.0f, 0.0f, 0.0f, 0, 0, 0, 0, 0, 0);
            appendQuad(0.0f, 0.0f, pm, fh, 0.0f, 0.0f, 0.0f, 0, 0, 0, 0, 0, 0);
            appendQuad(fw - pm, 0.0f, fw, fh, 0.0f, 0.0f, 0.0f, 0, 0, 0, 0, 0, 0);
        }

        // 1px selection outline around the selected image, sitting strictly outside the image bounds
        // in the gap / outer border so it never draws over any image pixels.
        if (hasSelectedRect && thumbLayout.thumbBorder > 0) {
            const float b = static_cast<float>(thumbLayout.thumbBorder);
            const float sr = thumbLayout.selectionColor[0];
            const float sg = thumbLayout.selectionColor[1];
            const float sb = thumbLayout.selectionColor[2];
            appendQuad(selX0 - b, selY0 - b, selX1 + b, selY0, sr, sg, sb, 0, 0, 0, 0, 0, 0);
            appendQuad(selX0 - b, selY1, selX1 + b, selY1 + b, sr, sg, sb, 0, 0, 0, 0, 0, 0);
            appendQuad(selX0 - b, selY0, selX0, selY1, sr, sg, sb, 0, 0, 0, 0, 0, 0);
            appendQuad(selX1, selY0, selX1 + b, selY1, sr, sg, sb, 0, 0, 0, 0, 0, 0);
        }

        // Slim vertical scrollbar when content exceeds window height.
        if (m.maxScrollY > 0.0) {
            const float trackX0 = static_cast<float>(m.fbWidth - thumbLayout.scrollbarPad - thumbLayout.scrollbarWidth);
            const float trackX1 = trackX0 + thumbLayout.scrollbarWidth;
            const float trackY0 = static_cast<float>(thumbLayout.pageMargin);
            const float trackY1 = static_cast<float>(std::max(thumbLayout.pageMargin + 20, m.fbHeight - thumbLayout.pageMargin));
            const float trackH = trackY1 - trackY0;
            appendQuad(trackX0, trackY0, trackX1, trackY1, 0.14f, 0.14f, 0.15f, 0, 0, 0, 0, 0, 0);

            const double contentH = m.maxScrollY + m.fbHeight;
            const float thumbH = std::clamp(static_cast<float>(trackH * (m.fbHeight / contentH)), 28.0f, trackH);
            const float frac = static_cast<float>(thumbScrollY / m.maxScrollY);
            const float thumbY0 = trackY0 + frac * (trackH - thumbH);
            appendQuad(trackX0, thumbY0, trackX1, thumbY0 + thumbH, 0.42f, 0.46f, 0.52f, 0, 0, 0, 0, 0, 0);
        }

        if (vertices.empty()) {
            // Degenerate zero-area quad so Renderable always has valid non-zero draw count.
            appendQuad(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
        }

        const auto vertCount = static_cast<uint32_t>(vertices.size());
        const auto idxCount = static_cast<uint32_t>(indices.size());
        // Spare trailing vertex so Vulkan strided attribute fetches on the final vertex stay in bounds.
        vertices.push_back({});

        filament::VertexBuffer* oldVb = nullptr;
        filament::IndexBuffer* oldIb = nullptr;
        bool buffersRecreated = false;

        if (thumbVertexBuffer == nullptr || vertCount > thumbVertexCapacity) {
            oldVb = thumbVertexBuffer;
            thumbVertexCapacity = std::max(std::bit_ceil(vertCount), 256u);
            thumbVertexBuffer = filament::VertexBuffer::Builder()
                    .vertexCount(thumbVertexCapacity + 1)
                    .bufferCount(1)
                    .attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
                            offsetof(ThumbVertex, x), sizeof(ThumbVertex))
                    .attribute(filament::VertexAttribute::COLOR, 0, filament::VertexBuffer::AttributeType::FLOAT4,
                            offsetof(ThumbVertex, r), sizeof(ThumbVertex))
                    .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
                            offsetof(ThumbVertex, u), sizeof(ThumbVertex))
                    .attribute(filament::VertexAttribute::UV1, 0, filament::VertexBuffer::AttributeType::FLOAT2,
                            offsetof(ThumbVertex, layer), sizeof(ThumbVertex))
                    .build(*engine);
            buffersRecreated = true;
        }
        if (thumbIndexBuffer == nullptr || idxCount > thumbIndexCapacity) {
            oldIb = thumbIndexBuffer;
            thumbIndexCapacity = std::max(std::bit_ceil(idxCount), 384u);
            thumbIndexBuffer = filament::IndexBuffer::Builder()
                    .indexCount(thumbIndexCapacity)
                    .bufferType(filament::IndexBuffer::IndexType::UINT)
                    .build(*engine);
            buffersRecreated = true;
        }

        thumbVertexBuffer->setBufferAt(*engine, 0, handedOver(std::move(vertices)));
        thumbIndexBuffer->setBuffer(*engine, handedOver(std::move(indices)));

        auto& rm = engine->getRenderableManager();
        if (!thumbGridBuilt) {
            filament::Box bounds;
            bounds.set({-1.0f, -1.0f, -0.01f}, {1.0f, 1.0f, 0.01f});
            filament::RenderableManager::Builder(1)
                    .boundingBox(bounds)
                    .material(0, thumbMaterialInstance)
                    .geometry(0, filament::RenderableManager::PrimitiveType::TRIANGLES,
                            thumbVertexBuffer, thumbIndexBuffer, 0, idxCount)
                    .culling(false)
                    .receiveShadows(false)
                    .castShadows(false)
                    .build(*engine, thumbGridEntity);
            thumbGridBuilt = true;
        } else {
            const auto instance = rm.getInstance(thumbGridEntity);
            rm.setGeometryAt(instance, 0, filament::RenderableManager::PrimitiveType::TRIANGLES,
                    thumbVertexBuffer, thumbIndexBuffer, 0, idxCount);
        }

        if (buffersRecreated && (oldVb != nullptr || oldIb != nullptr)) {
            engine->flushAndWait();
            if (oldVb != nullptr) engine->destroy(oldVb);
            if (oldIb != nullptr) engine->destroy(oldIb);
        }

        thumbGridDirty = false;
        starDirty = true;
    }

    void rebuildStarOverlayMesh(const int fbWidth, const int fbHeight) {
        if (starMaterialInstance == nullptr || engine == nullptr || scene == nullptr) {
            starDirty = false;
            return;
        }

        std::vector<QuadVertex> vertices;
        std::vector<uint32_t> indices;

        const auto appendStar = [&](const float x0, const float y0, const float x1, const float y1,
                                    const float vpW, const float vpH) {
            const float ndcX0 = (x0 / vpW) * 2.0f - 1.0f;
            const float ndcX1 = (x1 / vpW) * 2.0f - 1.0f;
            const float ndcY0 = 1.0f - (y0 / vpH) * 2.0f;
            const float ndcY1 = 1.0f - (y1 / vpH) * 2.0f;

            const auto base = static_cast<uint32_t>(vertices.size());
            // UV0 spans [-1, 1]^2 with +Y up so sdStar5 points upright.
            vertices.push_back({ndcX0, ndcY0, 0.0f, -1.0f,  1.0f});
            vertices.push_back({ndcX1, ndcY0, 0.0f,  1.0f,  1.0f});
            vertices.push_back({ndcX1, ndcY1, 0.0f,  1.0f, -1.0f});
            vertices.push_back({ndcX0, ndcY1, 0.0f, -1.0f, -1.0f});
            indices.push_back(base + 0);
            indices.push_back(base + 1);
            indices.push_back(base + 2);
            indices.push_back(base + 0);
            indices.push_back(base + 2);
            indices.push_back(base + 3);
        };

        if (thumbnailMode) {
            if (!thumbFiles.empty() && !favorites.empty() && fbWidth > 0 && fbHeight > 0) {
                const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
                const int firstRow = std::clamp(
                        static_cast<int>((thumbScrollY - thumbLayout.pageMargin) / m.stepY), 0, std::max(0, m.rows - 1));
                const int lastRow = std::clamp(
                        static_cast<int>((thumbScrollY + m.fbHeight - thumbLayout.pageMargin) / m.stepY), 0, std::max(0, m.rows - 1));
                const float starSize = std::clamp(static_cast<float>(thumbLayout.cellSize) * 0.14f, 18.0f, 30.0f);
                const float margin = 6.0f;
                const float vpW = static_cast<float>(m.fbWidth);
                const float vpH = static_cast<float>(m.fbHeight);

                for (int row = firstRow; row <= lastRow; row++) {
                    const float cellY = static_cast<float>(thumbLayout.pageMargin + row * m.stepY - thumbScrollY);
                    const size_t rowStart = static_cast<size_t>(row) * static_cast<size_t>(m.cols);
                    const size_t rowEnd = std::min(thumbFiles.size(), rowStart + static_cast<size_t>(m.cols));
                    for (size_t idx = rowStart; idx < rowEnd; idx++) {
                        if (isThumbDirectory(idx)) continue;
                        if (!favorites.contains(thumbFiles[idx])) continue;
                        const int col = static_cast<int>(idx - rowStart);
                        const float cellX = static_cast<float>(m.gridLeft + col * m.stepX);
                        const float x1 = cellX + static_cast<float>(thumbLayout.cellSize) - margin;
                        const float x0 = x1 - starSize;
                        const float y0 = cellY + margin;
                        const float y1 = y0 + starSize;
                        appendStar(x0, y0, x1, y1, vpW, vpH);
                    }
                }
            }
        } else if (!showingEmptyMessage && hasLoadedImage && !currentFilePath.empty() &&
                   favorites.contains(currentFilePath) && fbWidth > 0 && fbHeight > 0) {
            float vpW = static_cast<float>(fbWidth);
            float vpH = static_cast<float>(fbHeight);
            float imgW = vpW;
            float imgH = vpH;
            float imgRight = vpW;
            float imgTop = 0.0f;

            if (useMonitorBackdropWindow()) {
                const PixelRect fit = fittedImageRectInMonitor();
                vpW = static_cast<float>(std::max(1, fit.width()));
                vpH = static_cast<float>(std::max(1, fit.height()));
                imgW = vpW;
                imgH = vpH;
                imgRight = vpW;
                imgTop = 0.0f;
            } else if (imageWidth > 0 && imageHeight > 0) {
                const double windowAspect = static_cast<double>(fbWidth) / static_cast<double>(fbHeight);
                const double imageAspect = static_cast<double>(imageWidth) / static_cast<double>(imageHeight);
                float scaleX = 1.0f;
                float scaleY = 1.0f;
                if (windowAspect > imageAspect) {
                    scaleX = static_cast<float>(imageAspect / windowAspect);
                } else if (windowAspect < imageAspect) {
                    scaleY = static_cast<float>(windowAspect / imageAspect);
                }
                imgW = vpW * scaleX;
                imgH = vpH * scaleY;
                imgRight = (vpW + imgW) * 0.5f;
                imgTop = (vpH - imgH) * 0.5f;
            }

            const float starSize = std::clamp(std::min(imgW, imgH) * 0.07f, 20.0f, 40.0f);
            const float margin = std::clamp(starSize * 0.30f, 6.0f, 14.0f);
            const float x1 = imgRight - margin;
            const float x0 = x1 - starSize;
            const float y0 = imgTop + margin;
            const float y1 = y0 + starSize;
            appendStar(x0, y0, x1, y1, vpW, vpH);
        }

        if (vertices.empty()) {
            if (starInScene) {
                scene->remove(starEntity);
                starInScene = false;
            }
            starDirty = false;
            return;
        }

        const auto vertCount = static_cast<uint32_t>(vertices.size());
        const auto idxCount = static_cast<uint32_t>(indices.size());
        vertices.push_back({});

        filament::VertexBuffer* oldVb = nullptr;
        filament::IndexBuffer* oldIb = nullptr;
        bool buffersRecreated = false;

        if (starVertexBuffer == nullptr || vertCount > starVertexCapacity) {
            oldVb = starVertexBuffer;
            starVertexCapacity = std::max(std::bit_ceil(vertCount), 16u);
            starVertexBuffer = filament::VertexBuffer::Builder()
                    .vertexCount(starVertexCapacity + 1)
                    .bufferCount(1)
                    .attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
                            offsetof(QuadVertex, x), sizeof(QuadVertex))
                    .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
                            offsetof(QuadVertex, u), sizeof(QuadVertex))
                    .build(*engine);
            buffersRecreated = true;
        }
        if (starIndexBuffer == nullptr || idxCount > starIndexCapacity) {
            oldIb = starIndexBuffer;
            starIndexCapacity = std::max(std::bit_ceil(idxCount), 24u);
            starIndexBuffer = filament::IndexBuffer::Builder()
                    .indexCount(starIndexCapacity)
                    .bufferType(filament::IndexBuffer::IndexType::UINT)
                    .build(*engine);
            buffersRecreated = true;
        }

        starVertexBuffer->setBufferAt(*engine, 0, handedOver(std::move(vertices)));
        starIndexBuffer->setBuffer(*engine, handedOver(std::move(indices)));

        auto& rm = engine->getRenderableManager();
        if (!starBuilt) {
            filament::Box bounds;
            bounds.set({-1.0f, -1.0f, -0.01f}, {1.0f, 1.0f, 0.01f});
            filament::RenderableManager::Builder(1)
                    .boundingBox(bounds)
                    .material(0, starMaterialInstance)
                    .geometry(0, filament::RenderableManager::PrimitiveType::TRIANGLES,
                            starVertexBuffer, starIndexBuffer, 0, idxCount)
                    .priority(7)
                    .culling(false)
                    .receiveShadows(false)
                    .castShadows(false)
                    .build(*engine, starEntity);
            starBuilt = true;
        } else {
            const auto instance = rm.getInstance(starEntity);
            rm.setGeometryAt(instance, 0, filament::RenderableManager::PrimitiveType::TRIANGLES,
                    starVertexBuffer, starIndexBuffer, 0, idxCount);
        }

        if (!starInScene) {
            scene->addEntity(starEntity);
            starInScene = true;
        }

        if (buffersRecreated && (oldVb != nullptr || oldIb != nullptr)) {
            engine->flushAndWait();
            if (oldVb != nullptr) engine->destroy(oldVb);
            if (oldIb != nullptr) engine->destroy(oldIb);
        }

        starDirty = false;
    }

    void updateSlotLayout(WindowSlot& slot, const int explicitWidth = 0, const int explicitHeight = 0) {
        if (slot.window == nullptr || slot.view == nullptr) return;
        int fbWidth = explicitWidth;
        int fbHeight = explicitHeight;
        if (fbWidth <= 0 || fbHeight <= 0) {
            if (slot.hwnd != nullptr) {
                RECT client{};
                if (GetClientRect(slot.hwnd, &client)) {
                    fbWidth = client.right - client.left;
                    fbHeight = client.bottom - client.top;
                }
            }
            if (fbWidth <= 0 || fbHeight <= 0) {
                glfwGetFramebufferSize(slot.window, &fbWidth, &fbHeight);
            }
        }
        if (fbWidth <= 0 || fbHeight <= 0) return;

        slot.viewportWidth = fbWidth;
        slot.viewportHeight = fbHeight;

        if (thumbnailMode) {
            slot.view->setViewport({0, 0, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)});
            scheduleVisibleThumbnails(fbWidth, fbHeight);
            rebuildThumbGridMesh(fbWidth, fbHeight);
            rebuildStarOverlayMesh(fbWidth, fbHeight);
            return;
        }

        if (useMonitorBackdropWindow()) {
            const PixelRect fit = fittedImageRectInMonitor();
            const int vpBottom = std::max(0, fbHeight - fit.bottom);
            slot.view->setViewport({fit.left, vpBottom,
                    static_cast<uint32_t>(fit.width()), static_cast<uint32_t>(fit.height())});
            if (quadInScene) {
                auto& transforms = engine->getTransformManager();
                const auto instance = transforms.getInstance(quadEntity);
                transforms.setTransform(instance, mat4f::scaling(float3{1.0f, 1.0f, 1.0f}));
            }
            rebuildStarOverlayMesh(fbWidth, fbHeight);
            return;
        }

        slot.view->setViewport({0, 0, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)});

        if (quadInScene && imageWidth > 0 && imageHeight > 0) {
            const double windowAspect = static_cast<double>(fbWidth) / static_cast<double>(fbHeight);
            const double imageAspect = static_cast<double>(imageWidth) / static_cast<double>(imageHeight);
            float scaleX = 1.0f;
            float scaleY = 1.0f;
            if (windowAspect > imageAspect) {
                scaleX = static_cast<float>(imageAspect / windowAspect);
            } else if (windowAspect < imageAspect) {
                scaleY = static_cast<float>(windowAspect / imageAspect);
            }
            auto& transforms = engine->getTransformManager();
            const auto instance = transforms.getInstance(quadEntity);
            transforms.setTransform(instance, mat4f::scaling(float3{scaleX, scaleY, 1.0f}));
        }
        rebuildStarOverlayMesh(fbWidth, fbHeight);
    }

    bool renderSlot(WindowSlot& slot, const bool waitForPresent = false, const bool revealIfFirst = false) {
        if (slot.window == nullptr || engine == nullptr || slot.renderer == nullptr || slot.swapChain == nullptr) {
            return false;
        }
        if (glfwGetWindowAttrib(slot.window, GLFW_ICONIFIED) == GLFW_TRUE) return false;

        int fbWidth = 0;
        int fbHeight = 0;
        if (slot.hwnd != nullptr) {
            RECT client{};
            if (GetClientRect(slot.hwnd, &client)) {
                fbWidth = client.right - client.left;
                fbHeight = client.bottom - client.top;
            }
        }
        if (fbWidth <= 0 || fbHeight <= 0) return false;

        if (fbWidth != slot.viewportWidth || fbHeight != slot.viewportHeight) {
            updateSlotLayout(slot, fbWidth, fbHeight);
        } else {
            if (thumbnailMode && (thumbGridDirty || thumbQueueDirty)) {
                if (thumbQueueDirty) scheduleVisibleThumbnails(fbWidth, fbHeight);
                if (thumbGridDirty) rebuildThumbGridMesh(fbWidth, fbHeight);
            }
            if (starDirty) {
                rebuildStarOverlayMesh(fbWidth, fbHeight);
            }
        }

        bool presented = false;
        const int maxAttempts = waitForPresent ? 2 : 1;
        for (int attempt = 0; attempt < maxAttempts; attempt++) {
            if (slot.renderer->beginFrame(slot.swapChain)) {
                slot.renderer->render(slot.view);
                slot.renderer->endFrame();
                presented = true;
                break;
            }
            if (waitForPresent) {
                engine->flushAndWait();
            }
        }
        if (!presented) {
            needsRender = true;
            return false;
        }
        needsRender = false;

        bool flushed = false;
        if (waitForPresent || (revealIfFirst && !shown)) {
            engine->flushAndWait();
            flushed = true;
        }
        if (revealIfFirst && !shown) {
            if (ownerHwnd != nullptr) {
                ShowWindow(ownerHwnd, SW_SHOWNOACTIVATE);
            }
            glfwShowWindow(slot.window);
            if (slot.hwnd != nullptr) {
                SetForegroundWindow(slot.hwnd);
                SetFocus(slot.hwnd);
            }
            shown = true;
        }
        return flushed;
    }

    // Prepares and renders the new geometry/image into the hidden standby window while the active window
    // remains completely untouched, then swaps visibility on VBlank for a zero-stretch transition.
    bool swapToStandby(const WindowRect& targetRect, const std::optional<PixelRect>& targetClip) {
        WindowSlot& front = active();
        WindowSlot& back = standby();

        moveAndResizeSlot(back, targetRect, /*isHidden=*/true);
        if (targetClip.has_value()) {
            applyWindowRegion(back, *targetClip, false);
        } else {
            clearWindowRegion(back, false);
        }
        updateSlotLayout(back, targetRect.width, targetRect.height);
        const bool flushed = renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false);

        DwmFlush();
        SetWindowPos(back.hwnd, HWND_TOP, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(back.hwnd);
        SetFocus(back.hwnd);
        ShowWindow(front.hwnd, SW_HIDE);

        activeSlot = 1 - activeSlot;
        return flushed;
    }

    void uploadDecodedImage(LoadedImage& decoded, const std::string& label, const bool resizeWindow) {
        const uint32_t levels = mipLevelsFor(decoded.width, decoded.height);
        filament::Texture* newTexture = filament::Texture::Builder()
                .width(static_cast<uint32_t>(decoded.width))
                .height(static_cast<uint32_t>(decoded.height))
                .levels(levels)
                .sampler(filament::Texture::Sampler::SAMPLER_2D)
                .format(filament::Texture::InternalFormat::SRGB8_A8)
                .usage(filament::Texture::Usage::DEFAULT | filament::Texture::Usage::GEN_MIPMAPPABLE)
                .build(*engine);

        const size_t byteSize = static_cast<size_t>(decoded.width) * static_cast<size_t>(decoded.height) * 4u;
        unsigned char* rawPixels = decoded.pixels;
        decoded.pixels = nullptr;  // Ownership transferred to Filament.
        filament::Texture::PixelBufferDescriptor buffer(
                rawPixels,
                byteSize,
                filament::Texture::Format::RGBA,
                filament::Texture::Type::UBYTE,
                [](void* data, size_t, void*) {
                    LoadedImage holder;
                    holder.pixels = static_cast<unsigned char*>(data);
                    holder.release();
                });

        newTexture->setImage(*engine, 0, std::move(buffer));
        if (levels > 1) {
            newTexture->generateMipmaps(*engine);
        }
        if (shown) {
            engine->flushAndWait();
        }

        filament::TextureSampler sampler(
                levels > 1 ? filament::TextureSampler::MinFilter::LINEAR_MIPMAP_LINEAR
                           : filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        materialInstance->setParameter("picture", newTexture, sampler);

        filament::Texture* previousTexture = imageTexture;
        imageTexture = newTexture;
        imageWidth = decoded.width;
        imageHeight = decoded.height;
        hasLoadedImage = true;
        setSceneMode(false);

        bool flushed = false;
        applyBackgroundClearColors();
        if (!shown) {
            updateSlotLayout(active());
            needsRender = true;
        } else if (useMonitorBackdropWindow()) {
            const WindowRect monRect{
                    fullscreenMonitor.x, fullscreenMonitor.y,
                    fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
            const std::optional<PixelRect> targetClip = blackBackground
                    ? std::nullopt
                    : std::optional<PixelRect>(fittedImageRectInMonitor());
            const bool clipMatches = targetClip.has_value()
                    ? (active().clipRect == *targetClip)
                    : !active().clipRect.valid();
            if (clipMatches && matchesWindowRect(active().hwnd, monRect)) {
                updateSlotLayout(active(), monRect.width, monRect.height);
                DwmFlush();
                flushed = renderSlot(active(), true, false);
            } else {
                flushed = swapToStandby(monRect, targetClip);
            }
        } else if (resizeWindow) {
            const MonitorBounds monitor = monitorForWindow(activeWindow());
            const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                    ? ViewSizeMode::Actual
                    : ViewSizeMode::Fit80;
            const WindowRect targetRect = windowRectForImage(imageWidth, imageHeight, monitor, nonFsMode);
            if (matchesWindowRect(active().hwnd, targetRect) && !active().clipRect.valid()) {
                updateSlotLayout(active(), targetRect.width, targetRect.height);
                DwmFlush();
                flushed = renderSlot(active(), true, false);
            } else {
                flushed = swapToStandby(targetRect, std::nullopt);
            }
        } else {
            updateSlotLayout(active());
            DwmFlush();
            flushed = renderSlot(active(), true, false);
        }

        if (previousTexture != nullptr) {
            if (!flushed) {
                engine->flushAndWait();
            }
            engine->destroy(previousTexture);
        }

        log("Loaded image: " + label + " (" + std::to_string(imageWidth) + "x" + std::to_string(imageHeight) + ")");
    }

    bool loadImage(const std::filesystem::path& filePath, const bool resizeWindow, const bool updateFolderIndex) {
        LoadedImage decoded;
        if (std::optional<LoadedImage> prefetched = prefetcher.take(filePath)) {
            decoded = std::move(*prefetched);
        } else {
            decoded = decodeImageFile(filePath);
        }
        if (decoded.pixels == nullptr) {
            log(decoded.error);
            return false;
        }
        currentFilePath = resolveFullPath(filePath);
        showingEmptyMessage = false;
        thumbnailMode = false;
        uploadDecodedImage(decoded, utf8FromPath(filePath), resizeWindow);
        updateWindowTitle(currentFilePath);
        if (updateFolderIndex) {
            folderIndex.setCurrentFile(currentFilePath);
            folderWatcher.watch(currentFilePath.parent_path());
        }
        prefetcher.requestNeighbors();
        return true;
    }

    void navigateFavorite(const int delta) {
        if (delta == 0 || showingEmptyMessage) return;
        favorites.reloadIfChanged();
        if (favorites.empty()) return;

        if (thumbnailMode) {
            if (thumbFiles.size() <= thumbDirCount) return;
            const size_t imgCount = thumbFiles.size() - thumbDirCount;
            const int direction = delta > 0 ? 1 : -1;
            const int steps = std::abs(delta);
            size_t cur = (thumbSelected >= thumbDirCount)
                    ? (thumbSelected - thumbDirCount)
                    : (direction > 0 ? imgCount - 1 : 0);

            size_t targetImgIdx = cur;
            bool foundAny = false;
            for (int s = 0; s < steps; s++) {
                bool stepFound = false;
                for (size_t offset = 1; offset <= imgCount; offset++) {
                    const auto idx = static_cast<size_t>(
                            (static_cast<std::ptrdiff_t>(cur) + direction * static_cast<std::ptrdiff_t>(offset) +
                             static_cast<std::ptrdiff_t>(imgCount)) % static_cast<std::ptrdiff_t>(imgCount));
                    if (favorites.contains(thumbFiles[thumbDirCount + idx])) {
                        cur = idx;
                        targetImgIdx = idx;
                        stepFound = true;
                        foundAny = true;
                        break;
                    }
                }
                if (!stepFound) return;
            }
            if (foundAny) {
                selectThumbnailIndex(thumbDirCount + targetImgIdx, true);
            }
            return;
        }

        const std::vector<std::filesystem::path> files = folderIndex.allFiles();
        if (files.empty()) return;

        const size_t total = files.size();
        const int direction = delta > 0 ? 1 : -1;
        const int steps = std::abs(delta);
        size_t cur = std::min(folderIndex.currentIndex(), total - 1);

        size_t targetIdx = cur;
        bool foundAny = false;
        for (int s = 0; s < steps; s++) {
            bool stepFound = false;
            for (size_t offset = 1; offset <= total; offset++) {
                const auto idx = static_cast<size_t>(
                        (static_cast<std::ptrdiff_t>(cur) + direction * static_cast<std::ptrdiff_t>(offset) +
                         static_cast<std::ptrdiff_t>(total)) % static_cast<std::ptrdiff_t>(total));
                if (favorites.contains(files[idx])) {
                    cur = idx;
                    targetIdx = idx;
                    stepFound = true;
                    foundAny = true;
                    break;
                }
            }
            if (!stepFound) return;
        }

        if (!foundAny) return;

        if (hasLoadedImage && !currentFilePath.empty() && pathsEqual(files[targetIdx], currentFilePath)) {
            return;
        }
        // Try targetIdx first, and if it fails to decode, continue scanning favorites in direction.
        for (size_t offset = 0; offset < total; offset++) {
            const auto idx = static_cast<size_t>(
                    (static_cast<std::ptrdiff_t>(targetIdx) + direction * static_cast<std::ptrdiff_t>(offset) +
                     static_cast<std::ptrdiff_t>(total)) % static_cast<std::ptrdiff_t>(total));
            if (!favorites.contains(files[idx])) continue;
            if (hasLoadedImage && !currentFilePath.empty() && pathsEqual(files[idx], currentFilePath)) {
                return;
            }
            if (const std::optional<std::filesystem::path> chosen = folderIndex.selectIndex(idx);
                chosen.has_value() && loadImage(*chosen, !fullscreen, false)) {
                return;
            }
        }
    }

    void navigateFolder(const int delta) {
        if (delta == 0) return;
        const size_t total = folderIndex.imageCount();
        if (total <= 1) return;

        const int direction = delta > 0 ? 1 : -1;
        int stepDelta = delta;
        for (size_t attempt = 0; attempt < total; attempt++) {
            const std::optional<std::filesystem::path> nextPath = folderIndex.step(stepDelta);
            if (!nextPath.has_value()) return;
            if (loadImage(*nextPath, !fullscreen, false)) return;
            stepDelta = direction;
        }
    }

    void syncThumbFilesFromFolderIndex(
            const std::optional<std::filesystem::path>& focusPath = std::nullopt,
            const size_t fallbackIndex = 0) {
        std::vector<std::filesystem::path> dirs = folderIndex.allDirectories();
        std::vector<std::filesystem::path> imgs = folderIndex.allFiles();
        const size_t newDirCount = dirs.size();

        std::vector<std::filesystem::path> combined;
        combined.reserve(dirs.size() + imgs.size());
        for (auto& d : dirs) combined.push_back(std::move(d));
        for (auto& f : imgs) combined.push_back(std::move(f));

        if (combined != thumbFiles || newDirCount != thumbDirCount) {
            // Preserve already-uploaded GPU thumbnail layers across re-sorts/updates so
            // Thumbnail View stays instant with zero flicker or re-decode.
            std::unordered_map<std::wstring, uint32_t> pathToSlot;
            pathToSlot.reserve(thumbFileToSlot.size());
            for (const auto& [oldIdx, slotIdx] : thumbFileToSlot) {
                if (oldIdx < thumbFiles.size() && thumbGpuSlots[slotIdx].occupied) {
                    pathToSlot[thumbFiles[oldIdx].wstring()] = slotIdx;
                }
            }
            std::unordered_set<std::wstring> failedPaths;
            failedPaths.reserve(thumbFailedIndices.size());
            for (const size_t oldIdx : thumbFailedIndices) {
                if (oldIdx < thumbFiles.size()) {
                    failedPaths.insert(thumbFiles[oldIdx].wstring());
                }
            }

            thumbFolderGen++;
            thumbFiles = std::move(combined);
            thumbDirCount = newDirCount;
            thumbFileToSlot.clear();
            thumbFailedIndices.clear();

            std::array<bool, THUMB_GPU_SLOTS> slotKept{};
            for (size_t newIdx = 0; newIdx < thumbFiles.size(); newIdx++) {
                const std::wstring key = thumbFiles[newIdx].wstring();
                if (const auto it = pathToSlot.find(key); it != pathToSlot.end()) {
                    const uint32_t slotIdx = it->second;
                    slotKept[slotIdx] = true;
                    thumbGpuSlots[slotIdx].folderGeneration = thumbFolderGen;
                    thumbGpuSlots[slotIdx].fileIndex = newIdx;
                    thumbFileToSlot[newIdx] = slotIdx;
                }
                if (failedPaths.find(key) != failedPaths.end()) {
                    thumbFailedIndices.insert(newIdx);
                }
            }
            for (uint32_t i = 0; i < THUMB_GPU_SLOTS; i++) {
                if (!slotKept[i]) {
                    thumbGpuSlots[i].occupied = false;
                }
            }
            thumbCache.setFolder(thumbFolderGen, thumbFiles);
        }

        size_t nextSel = fallbackIndex;
        if (focusPath.has_value() && !focusPath->empty()) {
            for (size_t i = 0; i < thumbFiles.size(); i++) {
                if (pathsEqual(thumbFiles[i], *focusPath)) {
                    nextSel = i;
                    break;
                }
            }
        }
        thumbSelected = thumbFiles.empty() ? 0 : std::min(nextSel, thumbFiles.size() - 1);
        if (thumbSelected < thumbFiles.size()) {
            updateWindowTitle(thumbFiles[thumbSelected]);
        }
    }

    void applySortOrder(const FolderSortOrder order) {
        if (folderIndex.sortOrder() == order) return;
        const std::filesystem::path prevItemPath = activeContextPath();
        const std::filesystem::path focusImgPath = activeContextFilePath();
        const std::optional<std::filesystem::path> focusImg =
                focusImgPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusImgPath);
        folderIndex.setSortOrder(order, focusImg);
        prefetcher.requestNeighbors();
        if (thumbnailMode) {
            const std::optional<std::filesystem::path> thumbFocus =
                    prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
            syncThumbFilesFromFolderIndex(thumbFocus, thumbSelected);
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            needsRender = true;
        }
        log(std::string("Sort order: ") + (order == FolderSortOrder::LastModified ? "Last Modified" : "Name"));
    }

    void deleteCurrentImage() {
        if (transferInProgress || showingEmptyMessage) return;
        const std::filesystem::path target = activeContextFilePath();
        if (target.empty()) return;

        const size_t prevThumbIdx = thumbSelected;
        if (thumbnailMode && !isThumbDirectory(thumbSelected) && thumbSelected < thumbFiles.size()) {
            folderIndex.selectIndex(thumbSelected - thumbDirCount);
        }

        std::string err;
        if (!recycleFileToBin(active().hwnd, target, err)) {
            log(err);
            return;
        }

        favorites.remove(target);
        folderIndex.removeFile(target);
        folderWatcher.clearPending();
        log("Deleted to Recycle Bin: " + utf8FromPath(target));

        const size_t remainingImgs = folderIndex.imageCount();
        const size_t remainingDirs = folderIndex.allDirectories().size();
        if (remainingImgs == 0 && (!thumbnailMode || remainingDirs == 0)) {
            showEmptyFolderMessage();
            return;
        }

        if (thumbnailMode) {
            syncThumbFilesFromFolderIndex(std::nullopt, prevThumbIdx);
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            needsRender = true;
            return;
        }

        size_t idx = folderIndex.currentIndex();
        for (size_t attempt = 0; attempt < remainingImgs; attempt++) {
            const std::optional<std::filesystem::path> nextPath = folderIndex.selectIndex(idx % remainingImgs);
            if (nextPath.has_value() && loadImage(*nextPath, !fullscreen, false)) {
                return;
            }
            idx++;
        }
        showEmptyFolderMessage();
    }

    void handleExternalFolderChange() {
        if (transferInProgress) return;
        const std::filesystem::path watchedDir = activeFolderPath();
        if (watchedDir.empty()) return;

        const std::filesystem::path prevItemPath = activeContextPath();
        const std::filesystem::path prevImgFocus = activeContextFilePath();
        const std::optional<std::filesystem::path> focus =
                prevImgFocus.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevImgFocus);
        folderIndex.refresh(focus);
        const std::vector<std::filesystem::path> latestDirs = folderIndex.allDirectories();
        const std::vector<std::filesystem::path> latest = folderIndex.allFiles();
        favorites.reloadIfChanged();

        if (latest.empty() && (!thumbnailMode || latestDirs.empty())) {
            if (!showingEmptyMessage && (latestDirs.empty() || !thumbnailMode)) {
                showEmptyFolderMessage();
            }
            return;
        }

        if (showingEmptyMessage) {
            if (!latest.empty()) {
                for (size_t i = 0; i < latest.size(); i++) {
                    if (const std::optional<std::filesystem::path> chosen = folderIndex.selectIndex(i);
                        chosen.has_value() && loadImage(*chosen, true, false)) {
                        return;
                    }
                }
            }
            if (!latestDirs.empty()) {
                navigateThumbnailDirectory(watchedDir);
            }
            return;
        }

        if (thumbnailMode) {
            const std::optional<std::filesystem::path> thumbFocus =
                    prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
            syncThumbFilesFromFolderIndex(thumbFocus, thumbSelected);
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            needsRender = true;
            return;
        }

        const bool stillPresent = !currentFilePath.empty() && std::any_of(
                latest.begin(), latest.end(),
                [&](const std::filesystem::path& p) { return pathsEqual(p, currentFilePath); });
        if (stillPresent) {
            prefetcher.requestNeighbors();
            starDirty = true;
            needsRender = true;
            return;
        }

        size_t idx = folderIndex.currentIndex();
        for (size_t attempt = 0; attempt < latest.size(); attempt++) {
            const std::optional<std::filesystem::path> nextPath = folderIndex.selectIndex(idx % latest.size());
            if (nextPath.has_value() && loadImage(*nextPath, !fullscreen, false)) {
                return;
            }
            idx++;
        }
        showEmptyFolderMessage();
    }

    void toggleFavorite() {
        const std::filesystem::path target = activeContextFilePath();
        if (target.empty()) return;
        const bool isNowFav = favorites.toggle(target);
        starDirty = true;
        needsRender = true;
        log(std::string(isNowFav ? "Favorited: " : "Unfavorited: ") + utf8FromPath(target));
    }

    std::filesystem::path activeFolderPath() const {
        std::filesystem::path dir = folderIndex.directory();
        if (dir.empty()) {
            const std::filesystem::path target = activeContextFilePath();
            if (!target.empty()) {
                dir = resolveFullPath(target).parent_path();
            }
        }
        if (!dir.empty()) {
            dir = stripTrailingSeparators(resolveFullPath(dir));
        }
        return dir;
    }

    std::vector<std::filesystem::path> favoritesInCurrentFolder() const {
        const std::filesystem::path activeDir = activeFolderPath();
        if (activeDir.empty()) return {};
        std::vector<std::filesystem::path> matching;
        for (const std::filesystem::path& entry : favorites.entries()) {
            const std::filesystem::path parent = stripTrailingSeparators(entry.parent_path());
            if (!parent.empty() && pathsEqual(parent, activeDir)) {
                matching.push_back(entry);
            }
        }
        return matching;
    }

    void showEmptyFolderMessage() {
        constexpr int CARD_W = 560;
        constexpr int CARD_H = 220;

        std::vector<uint8_t> rgba = renderEmptyFolderCardRgba(CARD_W, CARD_H);
        filament::Texture* newTexture = filament::Texture::Builder()
                .width(static_cast<uint32_t>(CARD_W))
                .height(static_cast<uint32_t>(CARD_H))
                .levels(1)
                .sampler(filament::Texture::Sampler::SAMPLER_2D)
                .format(filament::Texture::InternalFormat::SRGB8_A8)
                .build(*engine);

        auto* kept = new std::vector<uint8_t>(std::move(rgba));
        filament::Texture::PixelBufferDescriptor buffer(
                kept->data(),
                kept->size(),
                filament::Texture::Format::RGBA,
                filament::Texture::Type::UBYTE,
                [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
                kept);
        newTexture->setImage(*engine, 0, std::move(buffer));
        if (shown) {
            engine->flushAndWait();
        }

        filament::TextureSampler sampler(
                filament::TextureSampler::MinFilter::LINEAR,
                filament::TextureSampler::MagFilter::LINEAR,
                filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
        materialInstance->setParameter("picture", newTexture, sampler);

        filament::Texture* previousTexture = imageTexture;
        imageTexture = newTexture;
        imageWidth = CARD_W;
        imageHeight = CARD_H;
        hasLoadedImage = false;
        showingEmptyMessage = true;
        thumbnailMode = false;
        fullscreen = false;
        currentFilePath.clear();
        thumbFiles.clear();
        thumbSelected = 0;

        setSceneMode(false);
        starDirty = true;
        applyBackgroundClearColors();

        const MonitorBounds monitor = monitorForWindow(activeWindow());
        const WindowRect targetRect = centeredWindowRect(CARD_W, CARD_H, monitor);
        bool flushed = false;
        if (shown) {
            if (matchesWindowRect(active().hwnd, targetRect) && !active().clipRect.valid()) {
                updateSlotLayout(active(), targetRect.width, targetRect.height);
                DwmFlush();
                flushed = renderSlot(active(), true, false);
            } else {
                flushed = swapToStandby(targetRect, std::nullopt);
            }
        }

        if (previousTexture != nullptr) {
            if (!flushed) {
                engine->flushAndWait();
            }
            engine->destroy(previousTexture);
        }

        const std::filesystem::path dir = folderIndex.directory();
        std::wstring title = L"epsydo - No images";
        if (!dir.empty() && !dir.filename().empty()) {
            title = dir.filename().wstring() + L" (empty)";
        }
        currentTitle = std::move(title);
        if (ownerHwnd != nullptr) SetWindowTextW(ownerHwnd, currentTitle.c_str());
        for (const WindowSlot& slot : slots) {
            if (slot.hwnd != nullptr) SetWindowTextW(slot.hwnd, currentTitle.c_str());
        }
        if (infoHwnd != nullptr) {
            refreshMetadataWindow();
        }
    }

    void requestCancelMoveTransfer() {
        moveCancelRequested.store(true, std::memory_order_relaxed);
        if (moveProgressCancelBtn != nullptr) {
            EnableWindow(moveProgressCancelBtn, FALSE);
            SetWindowTextW(moveProgressCancelBtn, L"Canceling...");
        }
        if (moveProgressLabel != nullptr) {
            SetWindowTextW(moveProgressLabel, L"Canceling transfer, finishing current file...");
        }
    }

    void openMoveProgressDialog(size_t totalFiles, const wchar_t* title = L"Moving Favorites");
    void closeMoveProgressDialog();
    void checkForDuplicates();

    bool loadNextNonPendingImage(const std::unordered_set<std::string>& pendingKeys) {
        const std::vector<std::filesystem::path> files = folderIndex.allFiles();
        if (files.empty()) return false;
        const size_t total = files.size();
        const size_t startIdx = std::min(folderIndex.currentIndex(), total - 1);
        for (size_t offset = 0; offset < total; offset++) {
            const size_t idx = (startIdx + offset) % total;
            const std::string key = FavoritesStore::normalizeKey(files[idx]);
            if (pendingKeys.find(key) != pendingKeys.end()) continue;
            const std::optional<std::filesystem::path> chosen = folderIndex.selectIndex(idx);
            if (chosen.has_value() && loadImage(*chosen, !fullscreen, false)) {
                return true;
            }
        }
        return false;
    }

    void moveFavorites() {
        if (transferInProgress) return;
        favorites.reloadIfChanged();
        const std::vector<std::filesystem::path> list = favoritesInCurrentFolder();
        if (list.empty()) {
            log("Move Favorites: no favorites in current folder");
            return;
        }

        contextMenuOpen = true;
        resetCursorIdle(true);
        const std::optional<std::filesystem::path> destOpt = pickDestinationFolderDialog(active().hwnd);
        contextMenuOpen = false;
        resetCursorIdle(true);
        if (!destOpt.has_value() || destOpt->empty()) return;

        const std::filesystem::path destDir = resolveFullPath(stripTrailingSeparators(*destOpt));
        const std::filesystem::path activeDir = activeFolderPath();
        const bool destIsCurrentDir = !activeDir.empty() && pathsEqual(activeDir, destDir);

        if (thumbnailMode && !isThumbDirectory(thumbSelected) && thumbSelected < thumbFiles.size()) {
            folderIndex.selectIndex(thumbSelected - thumbDirCount);
        }

        std::unordered_set<std::string> pendingKeys;
        pendingKeys.reserve(list.size());
        for (const std::filesystem::path& item : list) {
            pendingKeys.insert(FavoritesStore::normalizeKey(item));
        }

        struct CompletedMoveEvent {
            std::filesystem::path src;
            std::filesystem::path finalDest;
            MoveFileOutcome outcome = MoveFileOutcome::Failed;
            std::string error;
        };

        std::mutex eventMutex;
        std::vector<CompletedMoveEvent> completedEvents;
        std::wstring activeFilename;
        std::atomic<size_t> activeFileIndex{0};
        std::atomic<int> currentFileSubProgress{0};
        std::atomic<bool> workerDone{false};

        transferInProgress = true;
        moveCancelRequested.store(false, std::memory_order_relaxed);
        resetCursorIdle(true);
        openMoveProgressDialog(list.size());

        std::thread worker([&]() {
            MoveProgressContext progressCtx{&moveCancelRequested, &currentFileSubProgress};
            for (size_t i = 0; i < list.size(); i++) {
                if (moveCancelRequested.load(std::memory_order_relaxed)) {
                    break;
                }
                const std::filesystem::path& src = list[i];
                activeFileIndex.store(i, std::memory_order_relaxed);
                currentFileSubProgress.store(0, std::memory_order_relaxed);
                {
                    const std::lock_guard<std::mutex> lock(eventMutex);
                    activeFilename = src.filename().wstring();
                }

                std::filesystem::path finalDest;
                std::string moveError;
                const MoveFileOutcome outcome = moveFilePreservingTimestamps(
                        src, destDir, finalDest, moveError, &progressCtx);
                {
                    const std::lock_guard<std::mutex> lock(eventMutex);
                    completedEvents.push_back({src, std::move(finalDest), outcome, std::move(moveError)});
                }
                if (outcome == MoveFileOutcome::Cancelled) {
                    break;
                }
            }
            workerDone.store(true, std::memory_order_release);
        });

        bool currentImageMoved = false;
        bool anyMovedIntoCurrentDir = false;
        size_t processedCount = 0;
        int movedCount = 0;
        int failedCount = 0;
        bool cancelled = false;
        size_t lastDisplayedIndex = static_cast<size_t>(-1);
        int lastBarPos = -1;

        for (;;) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) {
                    requestCancelMoveTransfer();
                    continue;
                }
                if (moveProgressHwnd != nullptr && IsDialogMessageW(moveProgressHwnd, &msg)) {
                    continue;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            std::vector<CompletedMoveEvent> batch;
            std::wstring currentNameCopy;
            {
                const std::lock_guard<std::mutex> lock(eventMutex);
                batch.swap(completedEvents);
                currentNameCopy = activeFilename;
            }

            bool thumbNeedsUpdate = false;
            for (const CompletedMoveEvent& ev : batch) {
                pendingKeys.erase(FavoritesStore::normalizeKey(ev.src));
                if (ev.outcome == MoveFileOutcome::Cancelled) {
                    cancelled = true;
                    continue;
                }
                processedCount++;
                if (ev.outcome == MoveFileOutcome::Missing) {
                    favorites.remove(ev.src);
                    if (folderIndex.removeFile(ev.src) && thumbnailMode) {
                        thumbNeedsUpdate = true;
                    }
                    continue;
                }
                if (ev.outcome == MoveFileOutcome::Failed) {
                    failedCount++;
                    log(ev.error);
                    continue;
                }

                movedCount++;
                favorites.remove(ev.src);

                const bool actuallyRelocated = !pathsEqual(ev.src, ev.finalDest);
                if (actuallyRelocated) {
                    const bool removedFromFolder = folderIndex.removeFile(ev.src);
                    if (destIsCurrentDir) {
                        anyMovedIntoCurrentDir = true;
                    }
                    if (!thumbnailMode && !currentFilePath.empty() && pathsEqual(ev.src, currentFilePath)) {
                        // Immediately jump to the next remaining non-favorite image so the viewer
                        // never lingers on a file that was already moved out.
                        if (loadNextNonPendingImage(pendingKeys)) {
                            if (moveProgressHwnd != nullptr) {
                                SetWindowPos(moveProgressHwnd, HWND_TOP, 0, 0, 0, 0,
                                        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                            }
                        } else {
                            currentImageMoved = true;
                        }
                    } else if (thumbnailMode && removedFromFolder) {
                        thumbNeedsUpdate = true;
                    }
                } else if (thumbnailMode) {
                    starDirty = true;
                    thumbNeedsUpdate = true;
                }
            }

            if (thumbNeedsUpdate && thumbnailMode) {
                syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
                if (thumbFiles.empty()) {
                    updateWindowTitle({});
                }
                ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
                thumbQueueDirty = true;
                thumbGridDirty = true;
                starDirty = true;
                renderSlot(active());
            } else if (!thumbnailMode && needsRender) {
                renderSlot(active());
            }

            if (moveProgressHwnd != nullptr) {
                const bool cancelingNow = moveCancelRequested.load(std::memory_order_relaxed);
                const size_t dispIdx = activeFileIndex.load(std::memory_order_relaxed);
                if (!cancelingNow && dispIdx != lastDisplayedIndex && dispIdx < list.size()) {
                    lastDisplayedIndex = dispIdx;
                    const std::wstring status = L"Moving " + std::to_wstring(dispIdx + 1) + L" of "
                            + std::to_wstring(list.size()) + L": " + currentNameCopy;
                    SetWindowTextW(moveProgressLabel, status.c_str());
                }
                const int sub = workerDone.load(std::memory_order_acquire)
                        ? 0
                        : std::clamp(currentFileSubProgress.load(std::memory_order_relaxed), 0, 1000);
                const int barPos = std::min(
                        static_cast<int>(list.size() * 1000u),
                        static_cast<int>(processedCount * 1000u) + sub);
                if (barPos != lastBarPos) {
                    lastBarPos = barPos;
                    SendMessageW(moveProgressBar, PBM_SETPOS, static_cast<WPARAM>(barPos), 0);
                }
            }

            if (workerDone.load(std::memory_order_acquire)) {
                const std::lock_guard<std::mutex> lock(eventMutex);
                if (completedEvents.empty()) {
                    break;
                }
            }
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 15, QS_ALLINPUT);
        }

        if (worker.joinable()) {
            worker.join();
        }
        if (moveCancelRequested.load(std::memory_order_relaxed)) {
            cancelled = true;
        }
        closeMoveProgressDialog();
        transferInProgress = false;
        folderWatcher.clearPending();
        resetCursorIdle(true);

        if (anyMovedIntoCurrentDir) {
            const std::optional<std::filesystem::path> focus = thumbnailMode
                    ? (thumbSelected < thumbFiles.size() ? std::optional<std::filesystem::path>(thumbFiles[thumbSelected]) : std::nullopt)
                    : (currentFilePath.empty() ? std::nullopt : std::optional<std::filesystem::path>(currentFilePath));
            folderIndex.refresh(focus);
        }

        const size_t remainingCount = folderIndex.imageCount();
        const size_t remainingDirs = folderIndex.allDirectories().size();
        if (remainingCount == 0 && (!thumbnailMode || remainingDirs == 0)) {
            showEmptyFolderMessage();
        } else if (!thumbnailMode) {
            if (currentImageMoved) {
                bool loadedNext = false;
                size_t idx = folderIndex.currentIndex();
                for (size_t attempt = 0; attempt < remainingCount; attempt++) {
                    const std::optional<std::filesystem::path> nextPath = folderIndex.selectIndex(idx % remainingCount);
                    if (nextPath.has_value() && loadImage(*nextPath, !fullscreen, false)) {
                        loadedNext = true;
                        break;
                    }
                    idx++;
                }
                if (!loadedNext) {
                    showEmptyFolderMessage();
                }
            } else {
                prefetcher.requestNeighbors();
                starDirty = true;
                needsRender = true;
            }
        } else {
            syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            needsRender = true;
        }

        if (active().hwnd != nullptr && IsWindow(active().hwnd)) {
            SetForegroundWindow(active().hwnd);
            SetFocus(active().hwnd);
        }

        log("Moved " + std::to_string(movedCount) + " favorite(s) to " + utf8FromPath(destDir)
                + (cancelled ? " (canceled)" : "")
                + (failedCount > 0 ? (" (" + std::to_string(failedCount) + " failed)") : ""));
    }

    void cycleSortOrder() {
        const FolderSortOrder next = (folderIndex.sortOrder() == FolderSortOrder::LastModified)
                ? FolderSortOrder::Name
                : FolderSortOrder::LastModified;
        applySortOrder(next);
    }

    void navigateThumbnailDirectory(
            const std::filesystem::path& dirPath,
            const std::optional<std::filesystem::path>& focusChildPath = std::nullopt) {
        if (activeWindow() == nullptr) return;
        const std::filesystem::path cleanDir = resolveFullPath(stripTrailingSeparators(dirPath));
        std::error_code ec;
        if (!std::filesystem::is_directory(cleanDir, ec) || ec) return;

        folderIndex.setDirectory(cleanDir);
        folderWatcher.watch(cleanDir);
        const std::vector<std::filesystem::path> dirs = folderIndex.allDirectories();
        const std::vector<std::filesystem::path> imgs = folderIndex.allFiles();
        if (dirs.empty() && imgs.empty()) {
            showEmptyFolderMessage();
            return;
        }

        ensureThumbResourcesInitialized();
        const MonitorBounds monitor = (fullscreen || blackBackground)
                ? fullscreenMonitor
                : monitorForWindow(activeWindow());
        showingEmptyMessage = false;
        fullscreen = false;
        if (viewSizeMode == ViewSizeMode::Fullscreen) {
            viewSizeMode = ViewSizeMode::Fit80;
        }
        thumbnailMode = true;
        applyBackgroundClearColors();

        syncThumbFilesFromFolderIndex(focusChildPath, 0);

        const WindowRect targetRect = centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout);
        thumbScrollY = 0.0;
        ensureSelectedThumbVisible(targetRect.width, targetRect.height);
        rebuildThumbGridMesh(targetRect.width, targetRect.height);
        setSceneMode(true);
        swapToStandby(targetRect, std::nullopt);
    }

    void navigateToParentFolder() {
        if (transferInProgress) return;
        const std::filesystem::path curDir = activeFolderPath();
        if (curDir.empty()) {
            log("Navigate to parent skipped: active folder is empty");
            return;
        }
        const std::filesystem::path parent = stripTrailingSeparators(curDir.parent_path());
        if (parent.empty() || pathsEqual(parent, curDir)) {
            log("Navigate to parent skipped: already at root (" + utf8FromPath(curDir) + ")");
            return;
        }
        log("Navigate to parent: " + utf8FromPath(curDir) + " -> " + utf8FromPath(parent));
        navigateThumbnailDirectory(parent, curDir);
    }

    void enterThumbnailMode() {
        if (thumbnailMode || showingEmptyMessage || activeWindow() == nullptr) return;
        if (folderIndex.imageCount() == 0 && folderIndex.allDirectories().empty()) return;
        ensureThumbResourcesInitialized();

        const MonitorBounds monitor = (fullscreen || blackBackground)
                ? fullscreenMonitor
                : monitorForWindow(activeWindow());
        fullscreen = false;
        if (viewSizeMode == ViewSizeMode::Fullscreen) {
            viewSizeMode = ViewSizeMode::Fit80;
        }
        thumbnailMode = true;
        applyBackgroundClearColors();

        const std::optional<std::filesystem::path> focus =
                currentFilePath.empty() ? std::nullopt : std::optional<std::filesystem::path>(currentFilePath);
        syncThumbFilesFromFolderIndex(focus, thumbDirCount + folderIndex.currentIndex());

        const WindowRect targetRect = centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout);
        thumbScrollY = 0.0;
        ensureSelectedThumbVisible(targetRect.width, targetRect.height);
        rebuildThumbGridMesh(targetRect.width, targetRect.height);
        setSceneMode(true);
        swapToStandby(targetRect, std::nullopt);
    }

    void exitThumbnailModeAndOpenSelected(const bool toggledByKey = false) {
        if (!thumbnailMode) return;
        if (thumbSelected < thumbFiles.size() && isThumbDirectory(thumbSelected)) {
            if (!toggledByKey || !hasLoadedImage) {
                navigateThumbnailDirectory(thumbFiles[thumbSelected]);
                return;
            }
            // Pressed T while hovering a folder tile -> return to previously open image cleanly.
            thumbnailMode = false;
            setSceneMode(false);
            applyBackgroundClearColors();
            const MonitorBounds monitor = blackBackground ? monitorForWindow(activeWindow()) : monitorForWindow(activeWindow());
            if (blackBackground) {
                fullscreenMonitor = monitor;
                const WindowRect monRect{
                        monitor.x, monitor.y,
                        monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
                swapToStandby(monRect, std::nullopt);
                return;
            }
            const int contentW = imageWidth > 0 ? imageWidth : DEFAULT_WINDOW_WIDTH;
            const int contentH = imageHeight > 0 ? imageHeight : DEFAULT_WINDOW_HEIGHT;
            const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                    ? ViewSizeMode::Actual
                    : ViewSizeMode::Fit80;
            const WindowRect rect = windowRectForImage(contentW, contentH, monitor, nonFsMode);
            swapToStandby(rect, std::nullopt);
            return;
        }
        if (blackBackground) {
            fullscreenMonitor = monitorForWindow(activeWindow());
        }
        if (thumbSelected >= thumbDirCount && thumbSelected < thumbFiles.size()) {
            const std::optional<std::filesystem::path> chosen =
                    folderIndex.selectIndex(thumbSelected - thumbDirCount);
            if (chosen.has_value()) {
                if (loadImage(*chosen, true, false)) return;
            }
        }
        // Fallback if no images exist in folder or selected failed to decode.
        if (!hasLoadedImage) return;
        thumbnailMode = false;
        setSceneMode(false);
        applyBackgroundClearColors();
        const MonitorBounds monitor = blackBackground ? fullscreenMonitor : monitorForWindow(activeWindow());
        if (blackBackground) {
            const WindowRect monRect{
                    monitor.x, monitor.y,
                    monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
            swapToStandby(monRect, std::nullopt);
            return;
        }
        const int contentW = (hasLoadedImage && imageWidth > 0) ? imageWidth : DEFAULT_WINDOW_WIDTH;
        const int contentH = (hasLoadedImage && imageHeight > 0) ? imageHeight : DEFAULT_WINDOW_HEIGHT;
        const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                ? ViewSizeMode::Actual
                : ViewSizeMode::Fit80;
        const WindowRect rect = windowRectForImage(contentW, contentH, monitor, nonFsMode);
        swapToStandby(rect, std::nullopt);
    }

    void selectThumbnailIndex(const size_t newIndex, const bool scrollToShow) {
        if (thumbFiles.empty()) return;
        const size_t clamped = std::min(newIndex, thumbFiles.size() - 1);
        if (clamped == thumbSelected && !scrollToShow) return;
        thumbSelected = clamped;
        updateWindowTitle(thumbFiles[thumbSelected]);
        if (scrollToShow) {
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
        }
        thumbGridDirty = true;
        needsRender = true;
    }

    void handleThumbNavigation() {
        if (!thumbnailMode) {
            pendingThumbMoveX = 0;
            pendingThumbMoveY = 0;
            pendingThumbPage = 0;
            pendingThumbHome = false;
            pendingThumbEnd = false;
            pendingThumbScrollDelta = 0.0;
            return;
        }
        const int fbW = active().viewportWidth;
        const int fbH = active().viewportHeight;
        const ThumbGridMetrics m = computeThumbMetrics(fbW, fbH);

        if (const double scrollDelta = std::exchange(pendingThumbScrollDelta, 0.0); scrollDelta != 0.0) {
            const double nextScroll = std::clamp(thumbScrollY + scrollDelta, 0.0, m.maxScrollY);
            if (nextScroll != thumbScrollY) {
                thumbScrollY = nextScroll;
                thumbQueueDirty = true;
                thumbGridDirty = true;
                needsRender = true;
            }
        }

        if (thumbFiles.empty()) {
            pendingThumbMoveX = 0;
            pendingThumbMoveY = 0;
            pendingThumbPage = 0;
            pendingThumbHome = false;
            pendingThumbEnd = false;
            return;
        }

        ptrdiff_t idx = static_cast<ptrdiff_t>(thumbSelected);
        const ptrdiff_t maxIdx = static_cast<ptrdiff_t>(thumbFiles.size()) - 1;
        bool moved = false;

        if (std::exchange(pendingThumbHome, false)) {
            idx = 0;
            moved = true;
        }
        if (std::exchange(pendingThumbEnd, false)) {
            idx = maxIdx;
            moved = true;
        }
        if (const int dx = std::exchange(pendingThumbMoveX, 0); dx != 0) {
            idx = std::clamp<ptrdiff_t>(idx + dx, 0, maxIdx);
            moved = true;
        }
        if (const int dy = std::exchange(pendingThumbMoveY, 0); dy != 0) {
            idx = std::clamp<ptrdiff_t>(idx + static_cast<ptrdiff_t>(dy) * m.cols, 0, maxIdx);
            moved = true;
        }
        if (const int page = std::exchange(pendingThumbPage, 0); page != 0) {
            const int pageRows = std::max(1, m.visibleRows);
            const int curRow = static_cast<int>(idx / static_cast<ptrdiff_t>(m.cols));
            const int curCol = static_cast<int>(idx % static_cast<ptrdiff_t>(m.cols));
            const int curTopRow = std::clamp(
                    static_cast<int>(std::floor((thumbScrollY + 0.5) / static_cast<double>(m.stepY))),
                    0, std::max(0, m.rows - 1));
            const int maxTopRow = std::max(0, m.rows - pageRows);
            const int nextTopRow = std::clamp(curTopRow + page * pageRows, 0, maxTopRow);
            const int nextRow = std::clamp(curRow + page * pageRows, 0, std::max(0, m.rows - 1));
            idx = std::clamp<ptrdiff_t>(
                    static_cast<ptrdiff_t>(nextRow) * m.cols + curCol, 0, maxIdx);

            // Advance the page viewport directly in whole-row steps so grid lines never shift.
            const double targetScrollY = std::clamp(
                    static_cast<double>(nextTopRow) * static_cast<double>(m.stepY), 0.0, m.maxScrollY);
            if (targetScrollY != thumbScrollY) {
                thumbScrollY = targetScrollY;
                thumbQueueDirty = true;
                thumbGridDirty = true;
                needsRender = true;
            }
            selectThumbnailIndex(static_cast<size_t>(idx), false);
            ensureSelectedThumbVisible(fbW, fbH);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            needsRender = true;
            moved = false;
        }
        if (moved) {
            selectThumbnailIndex(static_cast<size_t>(idx), true);
        }
    }

    void openDirectoryInThumbnails(const std::filesystem::path& dirPath) {
        const std::filesystem::path cleanDir = stripTrailingSeparators(dirPath);
        FolderIndex probe;
        probe.setSortOrder(folderIndex.sortOrder());
        probe.setDirectory(cleanDir);
        if (probe.allDirectories().empty() && probe.allFiles().empty()) {
            showUserMessage("No supported images or folders found in: " + utf8FromPath(cleanDir), true);
            return;
        }
        navigateThumbnailDirectory(cleanDir);
    }

    void handleDroppedPath(const std::filesystem::path& droppedPath) {
        const std::filesystem::path clean = stripTrailingSeparators(droppedPath);
        std::error_code ec;
        if (!std::filesystem::exists(clean, ec) || ec) {
            showUserMessage("Path does not exist: " + utf8FromPath(droppedPath), true);
            return;
        }
        if (std::filesystem::is_directory(clean, ec) && !ec) {
            openDirectoryInThumbnails(clean);
            return;
        }
        std::error_code sizeEc;
        if (std::filesystem::file_size(clean, sizeEc) == 0 && !sizeEc) {
            showUserMessage("Image file is empty: " + utf8FromPath(clean), true);
            return;
        }
        if (!loadImage(clean, !fullscreen, true)) {
            showUserMessage("Could not open image: " + utf8FromPath(clean), true);
        }
    }

    void setViewSizeMode(const ViewSizeMode targetMode) {
        if (showingEmptyMessage || activeWindow() == nullptr) return;
        if (thumbnailMode) {
            if (isThumbDirectory(thumbSelected)) {
                navigateThumbnailDirectory(thumbFiles[thumbSelected]);
                return;
            }
            viewSizeMode = (targetMode == ViewSizeMode::Actual) ? ViewSizeMode::Actual : ViewSizeMode::Fit80;
            exitThumbnailModeAndOpenSelected();
            if (targetMode != ViewSizeMode::Fullscreen) {
                return;
            }
        }
        if (viewSizeMode == targetMode && fullscreen == (targetMode == ViewSizeMode::Fullscreen)) {
            return;
        }

        const MonitorBounds monitor = (fullscreen || blackBackground)
                ? fullscreenMonitor
                : monitorForWindow(activeWindow());
        viewSizeMode = targetMode;
        fullscreen = (targetMode == ViewSizeMode::Fullscreen);
        if (fullscreen || blackBackground) {
            fullscreenMonitor = monitor;
            const WindowRect monRect{
                    fullscreenMonitor.x, fullscreenMonitor.y,
                    fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
            const std::optional<PixelRect> targetClip = blackBackground
                    ? std::nullopt
                    : std::optional<PixelRect>(fittedImageRectInMonitor());
            const bool clipMatches = targetClip.has_value()
                    ? (active().clipRect == *targetClip)
                    : !active().clipRect.valid();
            if (clipMatches && matchesWindowRect(active().hwnd, monRect)) {
                updateSlotLayout(active(), monRect.width, monRect.height);
                DwmFlush();
                renderSlot(active(), true, false);
            } else {
                swapToStandby(monRect, targetClip);
            }
        } else {
            const int contentW = (hasLoadedImage && imageWidth > 0) ? imageWidth : DEFAULT_WINDOW_WIDTH;
            const int contentH = (hasLoadedImage && imageHeight > 0) ? imageHeight : DEFAULT_WINDOW_HEIGHT;
            const WindowRect rect = windowRectForImage(contentW, contentH, monitor, targetMode);
            swapToStandby(rect, std::nullopt);
        }
    }

    void cycleViewSizeMode() {
        if (showingEmptyMessage || activeWindow() == nullptr) return;
        if (thumbnailMode) {
            setViewSizeMode(ViewSizeMode::Fullscreen);
            return;
        }
        switch (viewSizeMode) {
            case ViewSizeMode::Fit80:
                setViewSizeMode(ViewSizeMode::Fullscreen);
                break;
            case ViewSizeMode::Fullscreen:
                setViewSizeMode(ViewSizeMode::Actual);
                break;
            case ViewSizeMode::Actual:
                setViewSizeMode(ViewSizeMode::Fit80);
                break;
        }
    }

    void exitFullscreen() {
        if (!fullscreen || activeWindow() == nullptr) return;
        setViewSizeMode(ViewSizeMode::Fit80);
    }

    void showContextMenu(const POINT screenPos) {
        if (transferInProgress) return;
        HWND hwnd = active().hwnd;
        if (hwnd == nullptr) return;

        // When right-clicking a thumbnail in Thumbnail View, select it so copy/open actions target it.
        if (thumbnailMode) {
            POINT clientPt = screenPos;
            if (ScreenToClient(hwnd, &clientPt)) {
                const int hit = hitTestThumbnail(clientPt.x, clientPt.y);
                if (hit >= 0) {
                    selectThumbnailIndex(static_cast<size_t>(hit), false);
                    renderSlot(active());
                }
            }
        }

        favorites.reloadIfChanged();
        const std::filesystem::path itemPath = activeContextPath();
        const std::filesystem::path targetPath = activeContextFilePath();
        const bool hasItem = !itemPath.empty();
        const bool hasFile = !targetPath.empty();
        const UINT itemFlags = MF_STRING | (hasItem ? MF_ENABLED : MF_GRAYED);
        const UINT fileFlags = MF_STRING | (hasFile ? MF_ENABLED : MF_GRAYED);
        const UINT infoFlags = MF_STRING | (hasFile ? MF_ENABLED : MF_GRAYED) |
                (infoHwnd != nullptr ? MF_CHECKED : MF_UNCHECKED);
        const bool isFav = hasFile && favorites.contains(targetPath);
        const UINT favFlags = MF_STRING | (hasFile ? MF_ENABLED : MF_GRAYED) | (isFav ? MF_CHECKED : MF_UNCHECKED);
        const bool hasFolderFavs = !favoritesInCurrentFolder().empty();
        const UINT folderFavFlags = MF_STRING | (hasFolderFavs ? MF_ENABLED : MF_GRAYED);
        const bool hasThumbItems = !showingEmptyMessage &&
                (folderIndex.imageCount() > 0 || !folderIndex.allDirectories().empty());
        const bool hasFolderImages = !showingEmptyMessage && folderIndex.imageCount() > 0;
        const UINT checkDupFlags = MF_STRING |
                ((!showingEmptyMessage && folderIndex.imageCount() >= 2) ? MF_ENABLED : MF_GRAYED);
        const UINT thumbFlags = MF_STRING | (hasThumbItems ? MF_ENABLED : MF_GRAYED) |
                (thumbnailMode ? MF_CHECKED : MF_UNCHECKED);
        const UINT parentFlags = MF_STRING | (hasParentFolder() ? MF_ENABLED : MF_GRAYED);
        const UINT blackBgFlags = MF_STRING | ((!thumbnailMode && !showingEmptyMessage) ? MF_ENABLED : MF_GRAYED) |
                (blackBackground ? MF_CHECKED : MF_UNCHECKED);
        const UINT sizePopupFlags = MF_POPUP | (hasFolderImages ? MF_ENABLED : MF_GRAYED);
        const UINT activeSizeCmd = (viewSizeMode == ViewSizeMode::Fullscreen)
                ? CMD_SIZE_FULLSCREEN
                : (viewSizeMode == ViewSizeMode::Actual ? CMD_SIZE_ACTUAL : CMD_SIZE_FIT80);
        const FolderSortOrder activeSort = folderIndex.sortOrder();
        const UINT activeSortCmd = (activeSort == FolderSortOrder::LastModified)
                ? CMD_SORT_LAST_MODIFIED
                : CMD_SORT_NAME;

        HMENU menu = CreatePopupMenu();
        if (menu == nullptr) return;
        AppendMenuW(menu, itemFlags, CMD_COPY_FILENAME, L"Copy Filename");
        AppendMenuW(menu, itemFlags, CMD_COPY_PATH, L"Copy Path");
        AppendMenuW(menu, fileFlags, CMD_COPY_IMAGE, L"Copy Image");
        AppendMenuW(menu, itemFlags, CMD_OPEN_FOLDER, L"Open Folder");
        AppendMenuW(menu, infoFlags, CMD_IMAGE_INFO, L"Image Info\tI");
        AppendMenuW(menu, fileFlags, CMD_DELETE, L"Delete\tD");
        AppendMenuW(menu, checkDupFlags, CMD_CHECK_DUPLICATES, L"Check for Duplicates");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, favFlags, CMD_TOGGLE_FAVORITE, L"Favorite\tSpace");
        AppendMenuW(menu, folderFavFlags, CMD_PREV_FAVORITE, L"Previous Favorite\t[");
        AppendMenuW(menu, folderFavFlags, CMD_NEXT_FAVORITE, L"Next Favorite\t]");
        AppendMenuW(menu, folderFavFlags, CMD_MOVE_FAVORITES, L"Move Favorites\tM");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, thumbFlags, CMD_THUMBNAILS, L"Thumbnails\tT");
        AppendMenuW(menu, parentFlags, CMD_PARENT_FOLDER, L"Parent Folder\tBackspace");
        if (HMENU sizeMenu = CreatePopupMenu()) {
            AppendMenuW(sizeMenu, MF_STRING, CMD_SIZE_FIT80, L"Fit 80%");
            AppendMenuW(sizeMenu, MF_STRING, CMD_SIZE_FULLSCREEN, L"Fullscreen");
            AppendMenuW(sizeMenu, MF_STRING, CMD_SIZE_ACTUAL, L"Actual Size");
            if (!thumbnailMode) {
                CheckMenuRadioItem(sizeMenu, CMD_SIZE_FIT80, CMD_SIZE_ACTUAL, activeSizeCmd, MF_BYCOMMAND);
            }
            if (!AppendMenuW(menu, sizePopupFlags, reinterpret_cast<UINT_PTR>(sizeMenu), L"View Size\tF11")) {
                DestroyMenu(sizeMenu);
            }
        }
        AppendMenuW(menu, blackBgFlags, CMD_BLACK_BACKGROUND, L"Black Background\tB");
        if (HMENU sortMenu = CreatePopupMenu()) {
            AppendMenuW(sortMenu, MF_STRING, CMD_SORT_LAST_MODIFIED, L"Last Modified");
            AppendMenuW(sortMenu, MF_STRING, CMD_SORT_NAME, L"Name");
            CheckMenuRadioItem(sortMenu, CMD_SORT_LAST_MODIFIED, CMD_SORT_NAME, activeSortCmd, MF_BYCOMMAND);
            if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sortMenu), L"Sort\tS")) {
                DestroyMenu(sortMenu);
            }
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, CMD_QUIT, L"Quit\tQ");

        contextMenuOpen = true;
        resetCursorIdle(true);
        SetForegroundWindow(hwnd);
        const UINT chosen = static_cast<UINT>(TrackPopupMenu(
                menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
                screenPos.x, screenPos.y, 0, hwnd, nullptr));
        DestroyMenu(menu);
        contextMenuOpen = false;
        resetCursorIdle(true);

        switch (chosen) {
            case CMD_COPY_FILENAME:
                if (hasItem) {
                    copyTextToClipboard(hwnd, resolveFullPath(itemPath).filename().wstring());
                }
                break;
            case CMD_COPY_PATH:
                if (hasItem) {
                    copyTextToClipboard(hwnd, resolveFullPath(itemPath).wstring());
                }
                break;
            case CMD_COPY_IMAGE:
                if (hasFile) {
                    copyImageToClipboard(hwnd, targetPath);
                }
                break;
            case CMD_OPEN_FOLDER:
                if (hasItem) {
                    openFolderSelectingFile(itemPath);
                }
                break;
            case CMD_IMAGE_INFO:
                toggleMetadataWindow();
                break;
            case CMD_DELETE:
                deleteCurrentImage();
                break;
            case CMD_CHECK_DUPLICATES:
                checkForDuplicates();
                break;
            case CMD_TOGGLE_FAVORITE:
                toggleFavorite();
                break;
            case CMD_PREV_FAVORITE:
                navigateFavorite(-1);
                break;
            case CMD_NEXT_FAVORITE:
                navigateFavorite(1);
                break;
            case CMD_MOVE_FAVORITES:
                moveFavorites();
                break;
            case CMD_THUMBNAILS:
                if (thumbnailMode) {
                    exitThumbnailModeAndOpenSelected(true);
                } else {
                    enterThumbnailMode();
                }
                break;
            case CMD_PARENT_FOLDER:
                navigateToParentFolder();
                break;
            case CMD_SIZE_FIT80:
                setViewSizeMode(ViewSizeMode::Fit80);
                break;
            case CMD_SIZE_FULLSCREEN:
                setViewSizeMode(ViewSizeMode::Fullscreen);
                break;
            case CMD_SIZE_ACTUAL:
                setViewSizeMode(ViewSizeMode::Actual);
                break;
            case CMD_BLACK_BACKGROUND:
                toggleBlackBackground();
                break;
            case CMD_SORT_LAST_MODIFIED:
                applySortOrder(FolderSortOrder::LastModified);
                break;
            case CMD_SORT_NAME:
                applySortOrder(FolderSortOrder::Name);
                break;
            case CMD_QUIT:
                closeRequested = true;
                break;
            default:
                break;
        }
    }

    void destroy() {
        closeMoveProgressDialog();
        if (moveProgressFont != nullptr) {
            DeleteObject(moveProgressFont);
            moveProgressFont = nullptr;
        }
        UnregisterClassW(MOVE_PROGRESS_WINDOW_CLASS, GetModuleHandleW(nullptr));
        closeMetadataWindow();
        if (infoFont != nullptr) {
            DeleteObject(infoFont);
            infoFont = nullptr;
        }
        UnregisterClassW(METADATA_WINDOW_CLASS, GetModuleHandleW(nullptr));
        folderWatcher.stop();
        folderIndex.stop();
        prefetcher.stop();
        thumbCache.stop();
        if (engine != nullptr) {
            engine->flushAndWait();
            if (starInScene) {
                scene->remove(starEntity);
                starInScene = false;
            }
            if (starBuilt) {
                engine->destroy(starEntity);
                utils::EntityManager::get().destroy(starEntity);
                starEntity = {};
                starBuilt = false;
            } else if (starEntity) {
                utils::EntityManager::get().destroy(starEntity);
                starEntity = {};
            }
            if (starVertexBuffer != nullptr) {
                engine->destroy(starVertexBuffer);
                starVertexBuffer = nullptr;
            }
            if (starIndexBuffer != nullptr) {
                engine->destroy(starIndexBuffer);
                starIndexBuffer = nullptr;
            }
            if (starMaterialInstance != nullptr) {
                engine->destroy(starMaterialInstance);
                starMaterialInstance = nullptr;
            }
            if (starMaterial != nullptr) {
                engine->destroy(starMaterial);
                starMaterial = nullptr;
            }
            if (thumbGridInScene) {
                scene->remove(thumbGridEntity);
                thumbGridInScene = false;
            }
            if (thumbGridBuilt) {
                engine->destroy(thumbGridEntity);
                utils::EntityManager::get().destroy(thumbGridEntity);
                thumbGridEntity = {};
                thumbGridBuilt = false;
            }
            if (thumbVertexBuffer != nullptr) {
                engine->destroy(thumbVertexBuffer);
                thumbVertexBuffer = nullptr;
            }
            if (thumbIndexBuffer != nullptr) {
                engine->destroy(thumbIndexBuffer);
                thumbIndexBuffer = nullptr;
            }
            if (thumbArrayTexture != nullptr) {
                engine->destroy(thumbArrayTexture);
                thumbArrayTexture = nullptr;
            }
            if (thumbMaterialInstance != nullptr) {
                engine->destroy(thumbMaterialInstance);
                thumbMaterialInstance = nullptr;
            }
            if (thumbMaterial != nullptr) {
                engine->destroy(thumbMaterial);
                thumbMaterial = nullptr;
            }
            if (quadInScene) {
                scene->remove(quadEntity);
                quadInScene = false;
            }
            if (quadEntity) {
                engine->destroy(quadEntity);
                utils::EntityManager::get().destroy(quadEntity);
                quadEntity = {};
            }
            if (imageTexture != nullptr) {
                engine->destroy(imageTexture);
                imageTexture = nullptr;
            }
            if (materialInstance != nullptr) {
                engine->destroy(materialInstance);
                materialInstance = nullptr;
            }
            if (material != nullptr) {
                engine->destroy(material);
                material = nullptr;
            }
            if (vertexBuffer != nullptr) {
                engine->destroy(vertexBuffer);
                vertexBuffer = nullptr;
            }
            if (indexBuffer != nullptr) {
                engine->destroy(indexBuffer);
                indexBuffer = nullptr;
            }
            for (WindowSlot& slot : slots) {
                if (slot.view != nullptr) {
                    engine->destroy(slot.view);
                    slot.view = nullptr;
                }
                if (slot.renderer != nullptr) {
                    engine->destroy(slot.renderer);
                    slot.renderer = nullptr;
                }
                if (slot.swapChain != nullptr) {
                    engine->destroy(slot.swapChain);
                    slot.swapChain = nullptr;
                }
            }
            if (cameraEntity) {
                engine->destroyCameraComponent(cameraEntity);
                utils::EntityManager::get().destroy(cameraEntity);
                cameraEntity = {};
                camera = nullptr;
            }
            if (scene != nullptr) {
                engine->destroy(scene);
                scene = nullptr;
            }
            filament::Engine::destroy(&engine);
            engine = nullptr;
        }
        for (WindowSlot& slot : slots) {
            if (slot.window != nullptr) {
                if (slot.hwnd != nullptr && slot.originalWndProc != nullptr) {
                    SetWindowLongPtrW(slot.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(slot.originalWndProc));
                    slot.originalWndProc = nullptr;
                }
                glfwDestroyWindow(slot.window);
                slot.window = nullptr;
                slot.hwnd = nullptr;
            }
        }
        if (ownerHwnd != nullptr) {
            DestroyWindow(ownerHwnd);
            ownerHwnd = nullptr;
            UnregisterClassW(OWNER_WINDOW_CLASS, GetModuleHandleW(nullptr));
        }
        if (appIconBig != nullptr) {
            DestroyIcon(appIconBig);
            appIconBig = nullptr;
        }
        if (appIconSmall != nullptr) {
            DestroyIcon(appIconSmall);
            appIconSmall = nullptr;
        }
    }
};

ViewerApp* activeApp = nullptr;

LRESULT CALLBACK metadataEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CHAR && wParam == 1) {
        return 0;  // Suppress beep on Ctrl+A in read-only EDIT control.
    }
    if (msg == WM_KEYDOWN) {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if (ctrl && !alt && wParam == 'A') {
            SendMessageW(hwnd, EM_SETSEL, 0, -1);
            return 0;
        }
        if ((!ctrl && !alt && wParam == 'I') || wParam == VK_ESCAPE) {
            if (activeApp != nullptr) {
                activeApp->closeMetadataWindow();
            }
            return 0;
        }
    }
    if (activeApp != nullptr && activeApp->originalInfoEditProc != nullptr) {
        return CallWindowProcW(activeApp->originalInfoEditProc, hwnd, msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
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

void applyMetadataWindowTheme(HWND hwnd, const bool darkMode) {
    if (hwnd == nullptr) return;
    const BOOL useDark = darkMode ? TRUE : FALSE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE (20 on Win10 2004+/Win11, 19 on earlier Win10 builds).
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &useDark, sizeof(useDark)))) {
        DwmSetWindowAttribute(hwnd, 19, &useDark, sizeof(useDark));
    }
}

LRESULT CALLBACK metadataWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if ((msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT) &&
        activeApp != nullptr && activeApp->infoDarkMode) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, RGB(255, 255, 255));
        SetBkColor(hdc, RGB(0, 0, 0));
        return reinterpret_cast<LRESULT>(GetStockObject(BLACK_BRUSH));
    }
    if (msg == WM_ERASEBKGND && activeApp != nullptr && activeApp->infoDarkMode) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        return 1;
    }
    if (msg == WM_SETTINGCHANGE && activeApp != nullptr) {
        const bool nowDark = isSystemDarkMode();
        if (nowDark != activeApp->infoDarkMode) {
            activeApp->infoDarkMode = nowDark;
            applyMetadataWindowTheme(hwnd, nowDark);
            InvalidateRect(hwnd, nullptr, TRUE);
            if (activeApp->infoEditHwnd != nullptr) {
                InvalidateRect(activeApp->infoEditHwnd, nullptr, TRUE);
            }
        }
    }
    if (msg == WM_SIZE && activeApp != nullptr && activeApp->infoEditHwnd != nullptr) {
        RECT client{};
        GetClientRect(hwnd, &client);
        MoveWindow(activeApp->infoEditHwnd, 0, 0,
                client.right - client.left, client.bottom - client.top, TRUE);
        return 0;
    }
    if (msg == WM_SETFOCUS && activeApp != nullptr && activeApp->infoEditHwnd != nullptr) {
        SetFocus(activeApp->infoEditHwnd);
        return 0;
    }
    if (msg == WM_KEYDOWN) {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if ((!ctrl && !alt && wParam == 'I') || wParam == VK_ESCAPE) {
            if (activeApp != nullptr) {
                activeApp->closeMetadataWindow();
            }
            return 0;
        }
    }
    if (msg == WM_CLOSE) {
        if (activeApp != nullptr) {
            activeApp->closeMetadataWindow();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ViewerApp::refreshMetadataWindow() {
    if (infoHwnd == nullptr || infoEditHwnd == nullptr) return;
    const std::filesystem::path targetPath = activeContextFilePath();
    const int knownW = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageWidth : 0;
    const int knownH = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageHeight : 0;
    const std::wstring text = formatImageMetadataReport(targetPath, knownW, knownH);
    std::wstring title = L"Image Info";
    if (!targetPath.empty()) {
        const std::wstring fname = resolveFullPath(targetPath).filename().wstring();
        if (!fname.empty()) title = fname + L" - Metadata";
    }
    SetWindowTextW(infoHwnd, title.c_str());
    SetWindowTextW(infoEditHwnd, text.c_str());
    SendMessageW(infoEditHwnd, EM_SETSEL, 0, 0);
}

void ViewerApp::openMetadataWindow() {
    if (infoHwnd != nullptr) {
        refreshMetadataWindow();
        SetForegroundWindow(infoHwnd);
        SetFocus(infoEditHwnd != nullptr ? infoEditHwnd : infoHwnd);
        return;
    }

    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = metadataWindowProc;
    wc.hInstance = instance;
    wc.hIcon = appIconBig;
    wc.hIconSm = appIconSmall;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = METADATA_WINDOW_CLASS;
    RegisterClassExW(&wc);

    infoDarkMode = isSystemDarkMode();

    int winX = CW_USEDEFAULT;
    int winY = CW_USEDEFAULT;
    int winW = 1024;
    int winH = 768;
    if (hasInfoSavedRect) {
        winX = infoSavedRect.left;
        winY = infoSavedRect.top;
        winW = std::max(320, static_cast<int>(infoSavedRect.right - infoSavedRect.left));
        winH = std::max(240, static_cast<int>(infoSavedRect.bottom - infoSavedRect.top));
    } else {
        const MonitorBounds mon = monitorForWindow(activeWindow());
        winW = std::min(winW, std::max(320, mon.width - 40));
        winH = std::min(winH, std::max(240, mon.height - 40));
        winX = mon.x + (mon.width - winW) / 2;
        winY = mon.y + (mon.height - winH) / 2;
    }

    infoHwnd = CreateWindowExW(
            0,
            METADATA_WINDOW_CLASS,
            L"Image Info",
            WS_OVERLAPPEDWINDOW,
            winX, winY, winW, winH,
            ownerHwnd,
            nullptr,
            instance,
            nullptr);
    if (infoHwnd == nullptr) return;

    applyMetadataWindowTheme(infoHwnd, infoDarkMode);

    if (appIconBig != nullptr) {
        SendMessageW(infoHwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIconBig));
    }
    if (appIconSmall != nullptr) {
        SendMessageW(infoHwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIconSmall));
    }

    RECT client{};
    GetClientRect(infoHwnd, &client);
    // Omit WS_HSCROLL and ES_AUTOHSCROLL so Win32 multiline EDIT wraps long lines to window width.
    infoEditHwnd = CreateWindowExW(
            0,
            L"EDIT",
            L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL |
                    ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            0, 0, client.right - client.left, client.bottom - client.top,
            infoHwnd,
            nullptr,
            instance,
            nullptr);

    if (infoEditHwnd != nullptr) {
        if (infoFont == nullptr) {
            HDC hdc = GetDC(infoHwnd);
            const int dpi = hdc != nullptr ? GetDeviceCaps(hdc, LOGPIXELSY) : 96;
            if (hdc != nullptr) ReleaseDC(infoHwnd, hdc);
            infoFont = CreateFontW(
                    -MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                    DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                    CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
        }
        if (infoFont != nullptr) {
            SendMessageW(infoEditHwnd, WM_SETFONT, reinterpret_cast<WPARAM>(infoFont), TRUE);
        }
        // Remove default 30KB Win32 EDIT cap so large XMP/JSON workflows fit completely.
        SendMessageW(infoEditHwnd, EM_SETLIMITTEXT, 0, 0);
        SendMessageW(infoEditHwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(10, 10));
        originalInfoEditProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(infoEditHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(metadataEditProc)));
    }

    refreshMetadataWindow();
    resetCursorIdle(true);
    ShowWindow(infoHwnd, SW_SHOWNORMAL);
    UpdateWindow(infoHwnd);
    if (infoEditHwnd != nullptr) {
        SetFocus(infoEditHwnd);
    }
}

void ViewerApp::closeMetadataWindow() {
    if (infoHwnd == nullptr) return;
    if (GetWindowRect(infoHwnd, &infoSavedRect)) {
        hasInfoSavedRect = true;
    }
    if (infoEditHwnd != nullptr && originalInfoEditProc != nullptr) {
        SetWindowLongPtrW(infoEditHwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(originalInfoEditProc));
        originalInfoEditProc = nullptr;
    }
    HWND toDestroy = infoHwnd;
    infoHwnd = nullptr;
    infoEditHwnd = nullptr;
    DestroyWindow(toDestroy);

    if (shown && active().hwnd != nullptr && IsWindow(active().hwnd)) {
        SetForegroundWindow(active().hwnd);
        SetFocus(active().hwnd);
    }
}

LRESULT CALLBACK moveProgressWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_COMMAND) {
        const WORD id = LOWORD(wParam);
        if (id == ID_MOVE_PROGRESS_CANCEL || id == IDCANCEL) {
            if (activeApp != nullptr) {
                activeApp->requestCancelMoveTransfer();
            }
            return 0;
        }
    }
    if (msg == WM_KEYDOWN && wParam == VK_ESCAPE) {
        if (activeApp != nullptr) {
            activeApp->requestCancelMoveTransfer();
        }
        return 0;
    }
    if (msg == WM_CLOSE) {
        if (activeApp != nullptr) {
            activeApp->requestCancelMoveTransfer();
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void ViewerApp::openMoveProgressDialog(const size_t totalFiles, const wchar_t* title) {
    closeMoveProgressDialog();

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_PROGRESS_CLASS;
    InitCommonControlsEx(&icc);

    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = moveProgressWindowProc;
    wc.hInstance = instance;
    wc.hIcon = appIconBig;
    wc.hIconSm = appIconSmall;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.lpszClassName = MOVE_PROGRESS_WINDOW_CLASS;
    RegisterClassExW(&wc);

    constexpr int DLG_W = 460;
    constexpr int DLG_H = 152;
    const MonitorBounds mon = monitorForWindow(activeWindow());
    const int dlgX = mon.x + (mon.width - DLG_W) / 2;
    const int dlgY = mon.y + (mon.height - DLG_H) / 2;

    moveProgressHwnd = CreateWindowExW(
            WS_EX_DLGMODALFRAME,
            MOVE_PROGRESS_WINDOW_CLASS,
            title != nullptr ? title : L"Moving Favorites",
            WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
            dlgX, dlgY, DLG_W, DLG_H,
            ownerHwnd,
            nullptr,
            instance,
            nullptr);
    if (moveProgressHwnd == nullptr) return;

    if (appIconBig != nullptr) {
        SendMessageW(moveProgressHwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(appIconBig));
    }
    if (appIconSmall != nullptr) {
        SendMessageW(moveProgressHwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(appIconSmall));
    }

    if (moveProgressFont == nullptr) {
        HDC hdc = GetDC(moveProgressHwnd);
        const int dpi = hdc != nullptr ? GetDeviceCaps(hdc, LOGPIXELSY) : 96;
        if (hdc != nullptr) ReleaseDC(moveProgressHwnd, hdc);
        moveProgressFont = CreateFontW(
                -MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    }

    RECT client{};
    GetClientRect(moveProgressHwnd, &client);
    const int cw = client.right - client.left;
    const int pad = 16;

    moveProgressLabel = CreateWindowExW(
            0, L"STATIC", L"Preparing transfer...",
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
            pad, 16, cw - pad * 2, 20,
            moveProgressHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_MOVE_PROGRESS_LABEL)),
            instance, nullptr);

    moveProgressBar = CreateWindowExW(
            0, PROGRESS_CLASSW, nullptr,
            WS_CHILD | WS_VISIBLE,
            pad, 44, cw - pad * 2, 22,
            moveProgressHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_MOVE_PROGRESS_BAR)),
            instance, nullptr);

    constexpr int BTN_W = 96;
    constexpr int BTN_H = 28;
    moveProgressCancelBtn = CreateWindowExW(
            0, L"BUTTON", L"Cancel",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            cw - pad - BTN_W, 78, BTN_W, BTN_H,
            moveProgressHwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(ID_MOVE_PROGRESS_CANCEL)),
            instance, nullptr);

    if (moveProgressFont != nullptr) {
        if (moveProgressLabel != nullptr) {
            SendMessageW(moveProgressLabel, WM_SETFONT, reinterpret_cast<WPARAM>(moveProgressFont), TRUE);
        }
        if (moveProgressCancelBtn != nullptr) {
            SendMessageW(moveProgressCancelBtn, WM_SETFONT, reinterpret_cast<WPARAM>(moveProgressFont), TRUE);
        }
    }

    if (moveProgressBar != nullptr) {
        const int maxRange = static_cast<int>(std::max<size_t>(1, totalFiles) * 1000u);
        SendMessageW(moveProgressBar, PBM_SETRANGE32, 0, static_cast<LPARAM>(maxRange));
        SendMessageW(moveProgressBar, PBM_SETPOS, 0, 0);
    }

    ShowWindow(moveProgressHwnd, SW_SHOWNORMAL);
    UpdateWindow(moveProgressHwnd);
    SetForegroundWindow(moveProgressHwnd);
    if (moveProgressCancelBtn != nullptr) {
        SetFocus(moveProgressCancelBtn);
    }
}

void ViewerApp::closeMoveProgressDialog() {
    if (moveProgressHwnd == nullptr) return;
    HWND toDestroy = moveProgressHwnd;
    moveProgressHwnd = nullptr;
    moveProgressLabel = nullptr;
    moveProgressBar = nullptr;
    moveProgressCancelBtn = nullptr;
    DestroyWindow(toDestroy);
}

void ViewerApp::checkForDuplicates() {
    if (transferInProgress || showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = folderIndex.allFiles();
    if (files.size() < 2) {
        contextMenuOpen = true;
        resetCursorIdle(true);
        MessageBoxW(active().hwnd, L"No duplicate images were found in this folder.",
                L"Check for Duplicates", MB_OK | MB_ICONINFORMATION);
        contextMenuOpen = false;
        resetCursorIdle(true);
        return;
    }

    struct FileMeta {
        std::filesystem::path path;
        uint64_t size = 0;
        uint64_t lastWriteTime = UINT64_MAX;
        uint64_t creationTime = UINT64_MAX;
    };

    auto fileTimeToU64 = [](const FILETIME& ft) -> uint64_t {
        return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
    };

    // Stage 1: Group by exact file size so uniquely sized files never need to be read.
    std::unordered_map<uint64_t, std::vector<FileMeta>> bySize;
    bySize.reserve(files.size());
    for (const std::filesystem::path& p : files) {
        WIN32_FILE_ATTRIBUTE_DATA attr{};
        if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &attr)) continue;
        if ((attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) continue;
        const uint64_t sz = (static_cast<uint64_t>(attr.nFileSizeHigh) << 32) |
                static_cast<uint64_t>(attr.nFileSizeLow);
        bySize[sz].push_back({p, sz, fileTimeToU64(attr.ftLastWriteTime), fileTimeToU64(attr.ftCreationTime)});
    }

    std::vector<FileMeta> candidates;
    for (auto& [sz, group] : bySize) {
        if (group.size() >= 2) {
            for (auto& item : group) {
                candidates.push_back(std::move(item));
            }
        }
    }

    if (candidates.empty()) {
        contextMenuOpen = true;
        resetCursorIdle(true);
        MessageBoxW(active().hwnd, L"No duplicate images were found in this folder.",
                L"Check for Duplicates", MB_OK | MB_ICONINFORMATION);
        contextMenuOpen = false;
        resetCursorIdle(true);
        return;
    }

    // Stage 2: Compute SHA-256 checksums for all size-matched candidates on a background thread.
    struct DuplicateItem {
        std::filesystem::path path;
        std::filesystem::path keptPath;
        uint64_t size = 0;
    };

    std::mutex scanMutex;
    std::wstring scanFilename;
    std::atomic<size_t> scanIndex{0};
    std::atomic<int> scanSubProgress{0};
    std::atomic<bool> scanDone{false};
    std::unordered_map<std::string, std::vector<FileMeta>> byHash;

    transferInProgress = true;
    moveCancelRequested.store(false, std::memory_order_relaxed);
    resetCursorIdle(true);
    openMoveProgressDialog(candidates.size(), L"Checking for Duplicates");

    std::thread scanWorker([&]() {
        for (size_t i = 0; i < candidates.size(); i++) {
            if (moveCancelRequested.load(std::memory_order_relaxed)) break;
            scanIndex.store(i, std::memory_order_relaxed);
            scanSubProgress.store(0, std::memory_order_relaxed);
            {
                const std::lock_guard<std::mutex> lock(scanMutex);
                scanFilename = candidates[i].path.filename().wstring();
            }
            if (auto digest = computeFileSha256(candidates[i].path, &moveCancelRequested, &scanSubProgress)) {
                std::string key(reinterpret_cast<const char*>(digest->data()), digest->size());
                byHash[std::move(key)].push_back(candidates[i]);
            }
        }
        scanDone.store(true, std::memory_order_release);
    });

    size_t lastScanDisp = static_cast<size_t>(-1);
    int lastScanBar = -1;
    while (!scanDone.load(std::memory_order_acquire)) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                requestCancelMoveTransfer();
                continue;
            }
            if (moveProgressHwnd != nullptr && IsDialogMessageW(moveProgressHwnd, &msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (moveProgressHwnd != nullptr) {
            const bool canceling = moveCancelRequested.load(std::memory_order_relaxed);
            const size_t idx = scanIndex.load(std::memory_order_relaxed);
            if (!canceling && idx != lastScanDisp && idx < candidates.size()) {
                lastScanDisp = idx;
                std::wstring name;
                {
                    const std::lock_guard<std::mutex> lock(scanMutex);
                    name = scanFilename;
                }
                const std::wstring status = L"Checking " + std::to_wstring(idx + 1) + L" of "
                        + std::to_wstring(candidates.size()) + L": " + name;
                SetWindowTextW(moveProgressLabel, status.c_str());
            }
            const int sub = std::clamp(scanSubProgress.load(std::memory_order_relaxed), 0, 1000);
            const int barPos = std::min(
                    static_cast<int>(candidates.size() * 1000u),
                    static_cast<int>(idx * 1000u) + sub);
            if (barPos != lastScanBar) {
                lastScanBar = barPos;
                SendMessageW(moveProgressBar, PBM_SETPOS, static_cast<WPARAM>(barPos), 0);
            }
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 15, QS_ALLINPUT);
    }

    if (scanWorker.joinable()) scanWorker.join();
    const bool scanCancelled = moveCancelRequested.load(std::memory_order_relaxed);
    closeMoveProgressDialog();
    transferInProgress = false;
    resetCursorIdle(true);

    if (scanCancelled) {
        if (active().hwnd != nullptr && IsWindow(active().hwnd)) {
            SetForegroundWindow(active().hwnd);
            SetFocus(active().hwnd);
        }
        return;
    }

    std::vector<DuplicateItem> duplicates;
    size_t duplicateGroups = 0;
    uint64_t totalDuplicateBytes = 0;

    for (auto& [hashKey, group] : byHash) {
        if (group.size() < 2) continue;
        duplicateGroups++;
        // Keep the oldest copy (smallest LastWriteTime; tiebreak by CreationTime, then shortest/earliest name).
        std::sort(group.begin(), group.end(), [](const FileMeta& a, const FileMeta& b) {
            if (a.lastWriteTime != b.lastWriteTime) return a.lastWriteTime < b.lastWriteTime;
            if (a.creationTime != b.creationTime) return a.creationTime < b.creationTime;
            const std::wstring nameA = a.path.filename().wstring();
            const std::wstring nameB = b.path.filename().wstring();
            if (nameA.size() != nameB.size()) return nameA.size() < nameB.size();
            return _wcsicmp(nameA.c_str(), nameB.c_str()) < 0;
        });
        const std::filesystem::path& kept = group[0].path;
        for (size_t i = 1; i < group.size(); i++) {
            duplicates.push_back({group[i].path, kept, group[i].size});
            totalDuplicateBytes += group[i].size;
        }
    }

    if (duplicates.empty()) {
        contextMenuOpen = true;
        resetCursorIdle(true);
        MessageBoxW(active().hwnd, L"No duplicate images were found in this folder.",
                L"Check for Duplicates", MB_OK | MB_ICONINFORMATION);
        contextMenuOpen = false;
        resetCursorIdle(true);
        return;
    }

    const std::wstring dupWord = (duplicates.size() == 1) ? L"duplicate image" : L"duplicate images";
    const std::wstring grpWord = (duplicateGroups == 1) ? L"group" : L"groups";
    const std::wstring prompt =
            L"Found " + std::to_wstring(duplicates.size()) + L" " + dupWord +
            L" across " + std::to_wstring(duplicateGroups) + L" " + grpWord +
            L" (" + formatBytesWide(totalDuplicateBytes) + L").\n\n"
            L"The oldest copy of each image will be kept.\n"
            L"Send the " + std::to_wstring(duplicates.size()) + L" " + dupWord + L" to the Recycle Bin?";

    contextMenuOpen = true;
    resetCursorIdle(true);
    const int answer = MessageBoxW(
            active().hwnd, prompt.c_str(), L"Check for Duplicates",
            MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
    contextMenuOpen = false;
    resetCursorIdle(true);
    if (answer != IDYES) {
        return;
    }

    // Stage 3: Send duplicates to Recycle Bin on a background thread with progress + Cancel.
    if (thumbnailMode && !isThumbDirectory(thumbSelected) && thumbSelected < thumbFiles.size()) {
        folderIndex.selectIndex(thumbSelected - thumbDirCount);
    }

    struct RecycledEvent {
        std::filesystem::path path;
        std::filesystem::path keptPath;
        bool ok = false;
        std::string error;
    };

    std::mutex delMutex;
    std::vector<RecycledEvent> delEvents;
    std::wstring delFilename;
    std::atomic<size_t> delIndex{0};
    std::atomic<bool> delDone{false};

    transferInProgress = true;
    moveCancelRequested.store(false, std::memory_order_relaxed);
    resetCursorIdle(true);
    openMoveProgressDialog(duplicates.size(), L"Deleting Duplicates");

    std::thread delWorker([&]() {
        for (size_t i = 0; i < duplicates.size(); i++) {
            if (moveCancelRequested.load(std::memory_order_relaxed)) break;
            delIndex.store(i, std::memory_order_relaxed);
            {
                const std::lock_guard<std::mutex> lock(delMutex);
                delFilename = duplicates[i].path.filename().wstring();
            }
            std::string err;
            const bool ok = recycleFileToBin(nullptr, duplicates[i].path, err);
            {
                const std::lock_guard<std::mutex> lock(delMutex);
                delEvents.push_back({duplicates[i].path, duplicates[i].keptPath, ok, std::move(err)});
            }
        }
        delDone.store(true, std::memory_order_release);
    });

    size_t delProcessed = 0;
    int deletedCount = 0;
    int failedCount = 0;
    size_t lastDelDisp = static_cast<size_t>(-1);
    int lastDelBar = -1;
    std::filesystem::path replacementForCurrent;

    for (;;) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                requestCancelMoveTransfer();
                continue;
            }
            if (moveProgressHwnd != nullptr && IsDialogMessageW(moveProgressHwnd, &msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        std::vector<RecycledEvent> batch;
        std::wstring nameCopy;
        {
            const std::lock_guard<std::mutex> lock(delMutex);
            batch.swap(delEvents);
            nameCopy = delFilename;
        }

        bool thumbChanged = false;
        for (const RecycledEvent& ev : batch) {
            delProcessed++;
            if (!ev.ok) {
                failedCount++;
                log(ev.error);
                continue;
            }
            deletedCount++;
            favorites.remove(ev.path);
            if (folderIndex.removeFile(ev.path) && thumbnailMode) {
                thumbChanged = true;
            }
            if (!thumbnailMode && !currentFilePath.empty() && pathsEqual(ev.path, currentFilePath)) {
                replacementForCurrent = ev.keptPath;
            }
        }

        if (thumbChanged && thumbnailMode) {
            syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            renderSlot(active());
        }

        if (moveProgressHwnd != nullptr) {
            const bool canceling = moveCancelRequested.load(std::memory_order_relaxed);
            const size_t idx = delIndex.load(std::memory_order_relaxed);
            if (!canceling && idx != lastDelDisp && idx < duplicates.size()) {
                lastDelDisp = idx;
                const std::wstring status = L"Deleting " + std::to_wstring(idx + 1) + L" of "
                        + std::to_wstring(duplicates.size()) + L": " + nameCopy;
                SetWindowTextW(moveProgressLabel, status.c_str());
            }
            const int barPos = static_cast<int>(delProcessed * 1000u);
            if (barPos != lastDelBar) {
                lastDelBar = barPos;
                SendMessageW(moveProgressBar, PBM_SETPOS, static_cast<WPARAM>(barPos), 0);
            }
        }

        if (delDone.load(std::memory_order_acquire)) {
            const std::lock_guard<std::mutex> lock(delMutex);
            if (delEvents.empty()) break;
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 15, QS_ALLINPUT);
    }

    if (delWorker.joinable()) delWorker.join();
    const bool delCancelled = moveCancelRequested.load(std::memory_order_relaxed);
    closeMoveProgressDialog();
    transferInProgress = false;
    folderWatcher.clearPending();
    resetCursorIdle(true);

    if (!thumbnailMode) {
        if (!replacementForCurrent.empty()) {
            const std::vector<std::filesystem::path> rem = folderIndex.allFiles();
            bool loaded = false;
            for (size_t i = 0; i < rem.size(); i++) {
                if (pathsEqual(rem[i], replacementForCurrent)) {
                    if (auto chosen = folderIndex.selectIndex(i);
                        chosen.has_value() && loadImage(*chosen, !fullscreen, false)) {
                        loaded = true;
                        break;
                    }
                }
            }
            if (!loaded && !rem.empty()) {
                if (auto chosen = folderIndex.selectIndex(folderIndex.currentIndex());
                    chosen.has_value()) {
                    loadImage(*chosen, !fullscreen, false);
                }
            }
        } else {
            prefetcher.requestNeighbors();
            starDirty = true;
            needsRender = true;
        }
    } else {
        syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        needsRender = true;
    }

    if (active().hwnd != nullptr && IsWindow(active().hwnd)) {
        SetForegroundWindow(active().hwnd);
        SetFocus(active().hwnd);
    }

    log("Check for Duplicates: recycled " + std::to_string(deletedCount) + " duplicate(s)"
            + (delCancelled ? " (canceled)" : "")
            + (failedCount > 0 ? (" (" + std::to_string(failedCount) + " failed)") : ""));
}

LRESULT CALLBACK ownerWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CLOSE) {
        if (activeApp != nullptr) {
            if (activeApp->transferInProgress) {
                if (activeApp->moveProgressHwnd != nullptr) {
                    SetForegroundWindow(activeApp->moveProgressHwnd);
                    FlashWindow(activeApp->moveProgressHwnd, TRUE);
                }
                return 0;
            }
            activeApp->closeRequested = true;
        }
        return 0;
    }
    if (msg == WM_ACTIVATE && LOWORD(wParam) != WA_INACTIVE && HIWORD(wParam) == 0) {
        if (activeApp != nullptr && activeApp->shown && activeApp->active().hwnd != nullptr) {
            SetForegroundWindow(activeApp->active().hwnd);
            SetFocus(activeApp->active().hwnd);
        }
        return 0;
    }
    if (msg == WM_SETFOCUS) {
        if (activeApp != nullptr && activeApp->shown && !IsIconic(hwnd) && activeApp->active().hwnd != nullptr) {
            SetFocus(activeApp->active().hwnd);
        }
        return 0;
    }
    if (msg == WM_SIZE && wParam == SIZE_RESTORED) {
        if (activeApp != nullptr && activeApp->shown && activeApp->active().hwnd != nullptr) {
            SetFocus(activeApp->active().hwnd);
            activeApp->needsRender = true;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

HWND createOwnerWindow(const int x, const int y, HICON bigIcon, HICON smallIcon) {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ownerWindowProc;
    wc.hInstance = instance;
    wc.hIcon = bigIcon;
    wc.hIconSm = smallIcon;
    wc.lpszClassName = OWNER_WINDOW_CLASS;
    RegisterClassExW(&wc);

    HWND owner = CreateWindowExW(
            WS_EX_APPWINDOW | WS_EX_LAYERED,
            OWNER_WINDOW_CLASS,
            L"epsydo",
            WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
            x, y, 1, 1,
            nullptr, nullptr, instance, nullptr);
    if (owner != nullptr) {
        if (bigIcon != nullptr) SendMessageW(owner, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
        if (smallIcon != nullptr) SendMessageW(owner, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
        const BOOL disableTransitions = TRUE;
        DwmSetWindowAttribute(owner, DWMWA_TRANSITIONS_FORCEDISABLED,
                &disableTransitions, sizeof(disableTransitions));
        SetLayeredWindowAttributes(owner, 0, 0, LWA_ALPHA);
    }
    return owner;
}

LRESULT CALLBACK borderlessWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CLOSE && activeApp != nullptr && activeApp->transferInProgress) {
        if (activeApp->moveProgressHwnd != nullptr) {
            SetForegroundWindow(activeApp->moveProgressHwnd);
            FlashWindow(activeApp->moveProgressHwnd, TRUE);
        }
        return 0;
    }
    if (msg == WM_NCHITTEST) {
        if (activeApp != nullptr && activeApp->useMonitorBackdropWindow()) {
            return HTCLIENT;
        }
        const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
        const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));
        RECT rect{};
        GetWindowRect(hwnd, &rect);

        const bool onLeft = x >= rect.left && x < rect.left + RESIZE_BORDER_PX;
        const bool onRight = x < rect.right && x >= rect.right - RESIZE_BORDER_PX;
        const bool onTop = y >= rect.top && y < rect.top + RESIZE_BORDER_PX;
        const bool onBottom = y < rect.bottom && y >= rect.bottom - RESIZE_BORDER_PX;

        if (onTop && onLeft) return HTTOPLEFT;
        if (onTop && onRight) return HTTOPRIGHT;
        if (onBottom && onLeft) return HTBOTTOMLEFT;
        if (onBottom && onRight) return HTBOTTOMRIGHT;
        if (onLeft) return HTLEFT;
        if (onRight) return HTRIGHT;
        if (onTop) return HTTOP;
        if (onBottom) return HTBOTTOM;

        // In Thumbnail View, clicking a tile interacts with it (HTCLIENT) while dragging background moves the window.
        if (activeApp != nullptr && activeApp->thumbnailMode) {
            POINT clientPt{x, y};
            if (ScreenToClient(hwnd, &clientPt) && activeApp->hitTestThumbnail(clientPt.x, clientPt.y) >= 0) {
                return HTCLIENT;
            }
            return HTCAPTION;
        }
        return HTCAPTION;
    }
    if ((msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE) && activeApp != nullptr) {
        POINT pt{};
        GetCursorPos(&pt);
        if (pt.x != activeApp->lastCursorPos.x || pt.y != activeApp->lastCursorPos.y) {
            activeApp->lastCursorPos = pt;
            activeApp->lastCursorMoveTime = std::chrono::steady_clock::now();
            activeApp->cursorHidden = false;
        }
    }
    if ((msg == WM_LBUTTONDOWN || msg == WM_NCLBUTTONDOWN ||
         msg == WM_RBUTTONDOWN || msg == WM_NCRBUTTONDOWN) && activeApp != nullptr) {
        activeApp->resetCursorIdle(true);
    }
    if (msg == WM_SETCURSOR && activeApp != nullptr &&
        activeApp->cursorHidden && !activeApp->thumbnailMode && !activeApp->contextMenuOpen) {
        const WORD hit = LOWORD(lParam);
        if (hit == HTCLIENT || hit == HTCAPTION) {
            SetCursor(nullptr);
            return TRUE;
        }
    }
    if (msg == WM_LBUTTONDOWN && activeApp != nullptr && activeApp->thumbnailMode) {
        activeApp->thumbDragTracking = true;
        activeApp->thumbDragStart = {
                static_cast<int>(static_cast<short>(LOWORD(lParam))),
                static_cast<int>(static_cast<short>(HIWORD(lParam)))};
    }
    if (msg == WM_MOUSEMOVE && activeApp != nullptr && activeApp->thumbnailMode && activeApp->thumbDragTracking) {
        if ((wParam & MK_LBUTTON) != 0) {
            const int mx = static_cast<int>(static_cast<short>(LOWORD(lParam)));
            const int my = static_cast<int>(static_cast<short>(HIWORD(lParam)));
            if (std::abs(mx - activeApp->thumbDragStart.x) > 4 ||
                std::abs(my - activeApp->thumbDragStart.y) > 4) {
                activeApp->thumbDragTracking = false;
                ReleaseCapture();
                SendMessageW(hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
                return 0;
            }
        } else {
            activeApp->thumbDragTracking = false;
        }
    }
    if ((msg == WM_LBUTTONUP || msg == WM_CAPTURECHANGED || msg == WM_CANCELMODE) && activeApp != nullptr) {
        activeApp->thumbDragTracking = false;
    }
    if ((msg == WM_XBUTTONDOWN || msg == WM_NCXBUTTONDOWN) && activeApp != nullptr && !activeApp->transferInProgress) {
        if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
            return TRUE;
        }
    }
    if ((msg == WM_XBUTTONUP || msg == WM_NCXBUTTONUP) && activeApp != nullptr && !activeApp->transferInProgress) {
        if (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) {
            activeApp->parentFolderRequested = true;
            return TRUE;
        }
    }
    if (msg == WM_APPCOMMAND && activeApp != nullptr && !activeApp->transferInProgress) {
        if (GET_APPCOMMAND_LPARAM(lParam) == APPCOMMAND_BROWSER_BACKWARD) {
            activeApp->parentFolderRequested = true;
            return TRUE;
        }
    }
    if (msg == WM_KEYDOWN && wParam == VK_BROWSER_BACK && activeApp != nullptr && !activeApp->transferInProgress) {
        activeApp->parentFolderRequested = true;
        return 0;
    }
    if (msg == WM_NCRBUTTONDOWN) {
        return 0;
    }
    if ((msg == WM_NCRBUTTONUP || msg == WM_RBUTTONUP) && activeApp != nullptr && activeApp->transferInProgress) {
        return 0;
    }
    if (msg == WM_NCRBUTTONUP || msg == WM_RBUTTONUP) {
        if (activeApp != nullptr) {
            POINT pt{};
            GetCursorPos(&pt);
            activeApp->pendingContextMenu = true;
            activeApp->pendingContextMenuPos = pt;
        }
        return 0;
    }
    if (msg == WM_WINDOWPOSCHANGING) {
        auto* pos = reinterpret_cast<WINDOWPOS*>(lParam);
        pos->flags |= SWP_NOCOPYBITS;
    }
    if (msg == WM_GETMINMAXINFO) {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize.x = MIN_WINDOW_SIZE;
        info->ptMinTrackSize.y = MIN_WINDOW_SIZE;
        return 0;
    }
    if (msg == WM_NCLBUTTONDBLCLK) {
        return 0;
    }
    if (msg == WM_ERASEBKGND) {
        return 1;
    }
    if (msg == WM_SYSCOMMAND && (wParam & 0xFFF0) == SC_KEYMENU) {
        return 0;
    }
    if (msg == WM_MENUCHAR) {
        return MAKELRESULT(0, MNC_CLOSE);
    }
    if (activeApp != nullptr) {
        if (WindowSlot* slot = activeApp->findSlot(hwnd); slot != nullptr && slot->originalWndProc != nullptr) {
            return CallWindowProcW(slot->originalWndProc, hwnd, msg, wParam, lParam);
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void onKey(GLFWwindow* window, const int key, int, const int action, const int mods) {
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;
    if (app->transferInProgress) return;
    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_Q) {
            app->closeRequested = true;
            return;
        }
        if (key == GLFW_KEY_T) {
            app->toggleThumbnailModeRequested = true;
            return;
        }
        if (key == GLFW_KEY_B && (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0) {
            app->toggleBlackBackgroundRequested = true;
            return;
        }
        if (key == GLFW_KEY_S && (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0) {
            app->cycleSortRequested = true;
            return;
        }
        if (key == GLFW_KEY_SPACE && (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0) {
            app->toggleFavoriteRequested = true;
            return;
        }
        if (key == GLFW_KEY_M && (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0) {
            app->moveFavoritesRequested = true;
            return;
        }
        if (key == GLFW_KEY_I && (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0) {
            app->toggleInfoRequested = true;
            return;
        }
        if (key == GLFW_KEY_D && (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0) {
            app->deleteRequested = true;
            return;
        }
        if ((key == GLFW_KEY_BACKSPACE && (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0) ||
            (key == GLFW_KEY_UP && (mods & GLFW_MOD_ALT) != 0)) {
            app->parentFolderRequested = true;
            return;
        }
        if (key == GLFW_KEY_F11 ||
            ((key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) && (mods & GLFW_MOD_ALT))) {
            app->toggleFullscreenRequested = true;
            return;
        }
        if (key == GLFW_KEY_ESCAPE) {
            if (app->thumbnailMode) {
                app->toggleThumbnailModeRequested = true;
            } else {
                app->exitFullscreenRequested = true;
            }
            return;
        }
        if (app->thumbnailMode && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)) {
            app->openSelectedThumbRequested = true;
            return;
        }
    }
    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if ((mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0) {
            if (key == GLFW_KEY_RIGHT_BRACKET) {
                app->pendingFavStep += 1;
                return;
            }
            if (key == GLFW_KEY_LEFT_BRACKET) {
                app->pendingFavStep -= 1;
                return;
            }
        }
        if (app->thumbnailMode) {
            if (key == GLFW_KEY_RIGHT) app->pendingThumbMoveX += 1;
            else if (key == GLFW_KEY_LEFT) app->pendingThumbMoveX -= 1;
            else if (key == GLFW_KEY_DOWN) app->pendingThumbMoveY += 1;
            else if (key == GLFW_KEY_UP) app->pendingThumbMoveY -= 1;
            else if (key == GLFW_KEY_PAGE_DOWN) app->pendingThumbPage += 1;
            else if (key == GLFW_KEY_PAGE_UP) app->pendingThumbPage -= 1;
            else if (key == GLFW_KEY_HOME) app->pendingThumbHome = true;
            else if (key == GLFW_KEY_END) app->pendingThumbEnd = true;
        } else {
            if (key == GLFW_KEY_RIGHT) {
                app->pendingStep += 1;
            } else if (key == GLFW_KEY_LEFT) {
                app->pendingStep -= 1;
            }
        }
    }
}

void onMouseButton(GLFWwindow* window, const int button, const int action, int) {
    if (button != GLFW_MOUSE_BUTTON_LEFT || action != GLFW_PRESS) return;
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || app->transferInProgress || !app->thumbnailMode || window != app->activeWindow()) return;

    double cx = 0.0;
    double cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    const int hit = app->hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
    if (hit < 0) return;

    const auto now = std::chrono::steady_clock::now();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - app->lastClickTime).count();
    const size_t hitIdx = static_cast<size_t>(hit);
    const bool isDoubleClick = (hitIdx == app->lastClickedThumb &&
            elapsedMs >= 0 && elapsedMs <= static_cast<long long>(GetDoubleClickTime()));

    app->lastClickedThumb = hitIdx;
    app->lastClickTime = now;
    app->selectThumbnailIndex(hitIdx, false);
    if (isDoubleClick) {
        app->openSelectedThumbRequested = true;
    }
}

void onScroll(GLFWwindow* window, double, const double yoffset) {
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || app->transferInProgress || !app->thumbnailMode || window != app->activeWindow()) return;
    const int step = std::max(1, app->thumbLayout.cellSize + app->thumbLayout.thumbGap);
    app->pendingThumbScrollDelta -= yoffset * static_cast<double>(step) * 0.5;
}

void onFramebufferSize(GLFWwindow* window, const int width, const int height) {
    if (width <= 0 || height <= 0) return;
    if (auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window))) {
        if (app->suppressResizeRender || window != app->activeWindow()) return;
        app->updateSlotLayout(app->active(), width, height);
        app->needsRender = true;
        if (app->shown) {
            app->renderSlot(app->active());
        }
    }
}

void onWindowRefresh(GLFWwindow* window) {
    if (auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window))) {
        if (app->suppressResizeRender || window != app->activeWindow()) return;
        app->needsRender = true;
        if (app->shown) {
            app->renderSlot(app->active());
        }
    }
}

void onDrop(GLFWwindow* window, const int pathCount, const char** paths) {
    if (pathCount <= 0 || paths == nullptr || paths[0] == nullptr) return;
    if (auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window))) {
        if (app->transferInProgress) return;
        app->pendingDropPath = pathFromUtf8(paths[0]);
    }
}

void run(StartupTarget target) {
    if (!glfwInit()) throw std::runtime_error("GLFW could not be started");

    ViewerApp app;
    activeApp = &app;

    try {
        const MonitorBounds primary = boundsOfMonitor(glfwGetPrimaryMonitor());
        const size_t initialThumbCount = target.folderDirs.size() + target.folderFiles.size();
        WindowRect initialRect = target.isDirectory
                ? centeredThumbWindowRect(initialThumbCount, primary, app.thumbLayout)
                : windowRectForImage(target.image.width, target.image.height, primary, app.viewSizeMode);

        HINSTANCE instance = GetModuleHandleW(nullptr);
        app.appIconBig = static_cast<HICON>(LoadImageW(
                instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
        app.appIconSmall = static_cast<HICON>(LoadImageW(
                instance, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

        app.ownerHwnd = createOwnerWindow(initialRect.x, initialRect.y, app.appIconBig, app.appIconSmall);

        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
        glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
        glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_FALSE);

        for (WindowSlot& slot : app.slots) {
            slot.window = glfwCreateWindow(initialRect.width, initialRect.height, "epsydo", nullptr, nullptr);
            if (slot.window == nullptr) {
                target.image.release();
                throw std::runtime_error("Window could not be created");
            }
            glfwSetWindowPos(slot.window, initialRect.x, initialRect.y);
            glfwSetWindowSizeLimits(slot.window, MIN_WINDOW_SIZE, MIN_WINDOW_SIZE, GLFW_DONT_CARE, GLFW_DONT_CARE);
            glfwSetWindowUserPointer(slot.window, &app);
            glfwSetKeyCallback(slot.window, onKey);
            glfwSetMouseButtonCallback(slot.window, onMouseButton);
            glfwSetScrollCallback(slot.window, onScroll);
            glfwSetFramebufferSizeCallback(slot.window, onFramebufferSize);
            glfwSetWindowRefreshCallback(slot.window, onWindowRefresh);
            glfwSetDropCallback(slot.window, onDrop);

            slot.hwnd = glfwGetWin32Window(slot.window);
            if (slot.hwnd != nullptr) {
                if (app.appIconBig != nullptr) {
                    SendMessageW(slot.hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(app.appIconBig));
                }
                if (app.appIconSmall != nullptr) {
                    SendMessageW(slot.hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(app.appIconSmall));
                }
                if (app.ownerHwnd != nullptr) {
                    SetWindowLongPtrW(slot.hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(app.ownerHwnd));
                    LONG_PTR exStyle = GetWindowLongPtrW(slot.hwnd, GWL_EXSTYLE);
                    exStyle &= ~WS_EX_APPWINDOW;
                    SetWindowLongPtrW(slot.hwnd, GWL_EXSTYLE, exStyle);
                }
                const BOOL disableTransitions = TRUE;
                DwmSetWindowAttribute(slot.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                        &disableTransitions, sizeof(disableTransitions));
                slot.originalWndProc = reinterpret_cast<WNDPROC>(
                        SetWindowLongPtrW(slot.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(borderlessWindowProc)));
            }
        }

        app.engine = filament::Engine::Builder()
                .backend(filament::Engine::Backend::VULKAN)
                .build();
        if (app.engine == nullptr) {
            target.image.release();
            throw std::runtime_error("Filament Vulkan engine could not be started");
        }

        app.scene = app.engine->createScene();
        app.cameraEntity = utils::EntityManager::get().create();
        app.camera = app.engine->createCamera(app.cameraEntity);
        app.camera->setProjection(filament::Camera::Projection::ORTHO, -1.0, 1.0, -1.0, 1.0, -1.0, 1.0);

        filament::Renderer::ClearOptions clear;
        clear.clearColor = {CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f};
        clear.clear = true;

        for (WindowSlot& slot : app.slots) {
            slot.swapChain = app.engine->createSwapChain(slot.hwnd);
            slot.renderer = app.engine->createRenderer();
            slot.renderer->setClearOptions(clear);
            slot.view = app.engine->createView();
            slot.view->setScene(app.scene);
            slot.view->setCamera(app.camera);
            slot.view->setPostProcessingEnabled(false);
            slot.view->setShadowingEnabled(false);
        }

        app.material = filament::Material::Builder()
                .package(IMAGE_MATERIAL, sizeof(IMAGE_MATERIAL))
                .build(*app.engine);
        app.materialInstance = app.material->createInstance();
        app.materialInstance->setParameter("background", float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});

        std::vector<QuadVertex> vertices = {
                {-1.0f,  1.0f, 0.0f, 0.0f, 0.0f},
                { 1.0f,  1.0f, 0.0f, 1.0f, 0.0f},
                { 1.0f, -1.0f, 0.0f, 1.0f, 1.0f},
                {-1.0f, -1.0f, 0.0f, 0.0f, 1.0f},
                { 0.0f,  0.0f, 0.0f, 0.0f, 0.0f},
        };
        std::vector<uint16_t> indices = {0, 1, 2, 0, 2, 3};

        app.vertexBuffer = filament::VertexBuffer::Builder()
                .vertexCount(static_cast<uint32_t>(vertices.size()))
                .bufferCount(1)
                .attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
                        offsetof(QuadVertex, x), sizeof(QuadVertex))
                .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
                        offsetof(QuadVertex, u), sizeof(QuadVertex))
                .build(*app.engine);
        app.vertexBuffer->setBufferAt(*app.engine, 0, handedOver(std::move(vertices)));

        app.indexBuffer = filament::IndexBuffer::Builder()
                .indexCount(static_cast<uint32_t>(indices.size()))
                .bufferType(filament::IndexBuffer::IndexType::USHORT)
                .build(*app.engine);
        app.indexBuffer->setBuffer(*app.engine, handedOver(std::move(indices)));

        app.quadEntity = utils::EntityManager::get().create();
        filament::Box bounds;
        bounds.set({-1.0f, -1.0f, -0.01f}, {1.0f, 1.0f, 0.01f});
        filament::RenderableManager::Builder(1)
                .boundingBox(bounds)
                .material(0, app.materialInstance)
                .geometry(0, filament::RenderableManager::PrimitiveType::TRIANGLES, app.vertexBuffer, app.indexBuffer, 0, 6)
                .culling(false)
                .receiveShadows(false)
                .castShadows(false)
                .build(*app.engine, app.quadEntity);
        app.engine->getTransformManager().create(app.quadEntity);

        app.starMaterial = filament::Material::Builder()
                .package(STAR_MATERIAL, sizeof(STAR_MATERIAL))
                .build(*app.engine);
        app.starMaterialInstance = app.starMaterial->createInstance();
        app.starEntity = utils::EntityManager::get().create();
        app.favorites.load();

        app.prefetcher.start(app.folderIndex);

        if (target.isDirectory) {
            app.ensureThumbResourcesInitialized();
            app.thumbnailMode = true;
            app.thumbFolderGen = 1;
            app.thumbDirCount = target.folderDirs.size();
            app.thumbFiles.clear();
            app.thumbFiles.reserve(target.folderDirs.size() + target.folderFiles.size());
            for (auto& d : target.folderDirs) app.thumbFiles.push_back(std::move(d));
            for (auto& f : target.folderFiles) app.thumbFiles.push_back(std::move(f));
            app.thumbSelected = 0;
            app.thumbScrollY = 0.0;
            app.folderIndex.setDirectory(target.path);
            app.folderWatcher.watch(target.path);
            app.thumbCache.setFolder(app.thumbFolderGen, app.thumbFiles);
            if (!app.thumbFiles.empty()) {
                app.updateWindowTitle(app.thumbFiles[0]);
            }
            app.updateSlotLayout(app.active(), initialRect.width, initialRect.height);
            app.setSceneMode(true);
            app.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/true);
        } else {
            app.currentFilePath = resolveFullPath(target.path);
            app.uploadDecodedImage(target.image, utf8FromPath(target.path), false);
            app.updateWindowTitle(app.currentFilePath);
            app.folderIndex.setCurrentFile(app.currentFilePath);
            app.folderWatcher.watch(app.currentFilePath.parent_path());
            app.prefetcher.requestNeighbors();
            app.updateSlotLayout(app.active(), initialRect.width, initialRect.height);
            app.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/true);
        }

        app.resetCursorIdle(false);

        while (!app.closeRequested &&
               !glfwWindowShouldClose(app.slots[0].window) &&
               !glfwWindowShouldClose(app.slots[1].window)) {
            if (std::exchange(app.pendingContextMenu, false)) {
                app.showContextMenu(app.pendingContextMenuPos);
            }
            if (std::exchange(app.toggleThumbnailModeRequested, false)) {
                if (app.thumbnailMode) {
                    app.exitThumbnailModeAndOpenSelected(true);
                } else {
                    app.enterThumbnailMode();
                }
            }
            if (std::exchange(app.parentFolderRequested, false)) {
                app.navigateToParentFolder();
            }
            if (std::exchange(app.cycleSortRequested, false)) {
                app.cycleSortOrder();
            }
            if (std::exchange(app.toggleFavoriteRequested, false)) {
                app.toggleFavorite();
            }
            if (std::exchange(app.moveFavoritesRequested, false)) {
                app.moveFavorites();
            }
            if (std::exchange(app.toggleInfoRequested, false)) {
                app.toggleMetadataWindow();
            }
            if (std::exchange(app.deleteRequested, false)) {
                app.deleteCurrentImage();
            }
            if (std::exchange(app.openSelectedThumbRequested, false)) {
                app.exitThumbnailModeAndOpenSelected();
            }
            if (std::exchange(app.toggleFullscreenRequested, false)) {
                app.cycleViewSizeMode();
            }
            if (std::exchange(app.toggleBlackBackgroundRequested, false)) {
                app.toggleBlackBackground();
            }
            if (std::exchange(app.exitFullscreenRequested, false)) {
                app.exitFullscreen();
            }
            if (!app.pendingDropPath.empty()) {
                const std::filesystem::path dropped = std::exchange(app.pendingDropPath, {});
                app.handleDroppedPath(dropped);
            }
            if (!app.transferInProgress && app.folderWatcher.consumeDebouncedChange()) {
                app.handleExternalFolderChange();
            }
            if (const int favStep = std::exchange(app.pendingFavStep, 0); favStep != 0) {
                app.navigateFavorite(favStep);
            }
            if (app.thumbnailMode) {
                app.handleThumbNavigation();
                if (app.pollAndUploadCompletedThumbs()) {
                    app.thumbGridDirty = true;
                    app.needsRender = true;
                }
            } else if (const int step = std::exchange(app.pendingStep, 0); step != 0) {
                app.navigateFolder(step);
            }
            app.updateCursorAutoHide();
            if (app.needsRender) {
                app.renderSlot(app.active());
            }
            const double waitSeconds = (app.thumbnailMode && app.thumbCache.hasPendingWork()) ? 0.012 : 0.05;
            glfwWaitEventsTimeout(waitSeconds);
        }
    } catch (...) {
        app.destroy();
        activeApp = nullptr;
        glfwTerminate();
        throw;
    }

    app.destroy();
    activeApp = nullptr;
    glfwTerminate();
}

}  // namespace

int main(int, char**) {
    HANDLE inheritedStderr = GetStdHandle(STD_ERROR_HANDLE);
    hasInheritedStderr = inheritedStderr != nullptr && inheritedStderr != INVALID_HANDLE_VALUE;

    const CommandLineOptions options = parseCommandLine();
    if (options.install || options.uninstall) {
        const InstallResult result = options.uninstall ? runUninstall() : runInstall();
        const bool wroteConsole = writeToConsole(result.summary);
        if (!wroteConsole) {
            const char* title = options.uninstall
                    ? (result.success ? "epsydo uninstalled" : "epsydo uninstall failed")
                    : (result.success ? "epsydo installed" : "epsydo install failed");
            MessageBoxA(nullptr, result.summary.c_str(), title,
                    MB_OK | (result.success ? MB_ICONINFORMATION : MB_ICONERROR));
        }
        return result.success ? 0 : 1;
    }

    if (options.imagePath.empty()) {
        showUserMessage("No image or folder specified.\nUsage: epsydo.exe <image-or-folder> | install | uninstall", true);
        return 1;
    }

    const std::filesystem::path cleanTarget = stripTrailingSeparators(options.imagePath);
    std::error_code fsEc;
    if (!std::filesystem::exists(cleanTarget, fsEc) || fsEc) {
        showUserMessage("Path does not exist: " + utf8FromPath(options.imagePath), true);
        return 1;
    }

    StartupTarget target;
    target.path = cleanTarget;
    if (std::filesystem::is_directory(cleanTarget, fsEc) && !fsEc) {
        target.isDirectory = true;
        FolderIndex probe;
        probe.setDirectory(cleanTarget);
        target.folderDirs = probe.allDirectories();
        target.folderFiles = probe.allFiles();
        if (target.folderDirs.empty() && target.folderFiles.empty()) {
            showUserMessage("No supported images or folders found in: " + utf8FromPath(cleanTarget), true);
            return 1;
        }
    } else {
        std::error_code sizeEc;
        if (std::filesystem::file_size(cleanTarget, sizeEc) == 0 && !sizeEc) {
            showUserMessage("Image file is empty: " + utf8FromPath(cleanTarget), true);
            return 1;
        }
        target.image = decodeImageFile(cleanTarget);
        if (target.image.pixels == nullptr) {
            showUserMessage(target.image.error, true);
            return 1;
        }
    }

    if (!hasInheritedStderr) {
        const std::filesystem::path stderrPath = epsydoStderrLogPath();
        _wfreopen(stderrPath.c_str(), L"w", stderr);
    }
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    std::signal(SIGABRT, onAbortSignal);
    std::set_terminate(onTerminate);
    SetUnhandledExceptionFilter(onUnhandledException);
    utils::Panic::setPanicHandler(onFilamentPanic, nullptr);

    try {
        run(std::move(target));
    } catch (const std::exception& error) {
        reportFatalException(error.what());
        return 1;
    }
    return 0;
}
