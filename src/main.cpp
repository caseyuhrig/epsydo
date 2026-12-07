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
//   Right-click                      Context menu (Copy Filename/Path/Image, Open Folder, Thumbnails)
//   Drag-and-drop image file         Load image (auto-sizes & centers window)
//   Right / Left arrow               Next / previous image (or move selection in Thumbnail View)
//   Up / Down / PgUp / PgDn / Wheel  Navigate & scroll in Thumbnail View
//   T                                Toggle between Image View and Thumbnail View
//   Enter / Double-click             Open selected thumbnail in Image View
//   Alt+Enter / F11                  Toggle fullscreen'ish mode (transparent margins)
//   Esc                              Return to normal Image View
//   Q                                Close

#include "folder_index.h"
#include "image_io.h"
#include "install.h"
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
#include <dwmapi.h>
#include <shellapi.h>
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
constexpr uint32_t THUMB_GPU_SLOTS = 256;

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

constexpr wchar_t OWNER_WINDOW_CLASS[] = L"epsydo_owner_window";
constexpr WORD IDI_APP_ICON = 101;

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

// Sizes the window to the image, or scales down maintaining aspect ratio to 80% of the monitor if larger,
// then centers the window on that monitor.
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

    if (itemCount >= maxCapacity) {
        WindowRect rect;
        rect.width = maxW;
        rect.height = maxH;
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

    // Thumbnail mode state.
    ThumbLayout thumbLayout;
    bool thumbnailMode = false;
    bool thumbDragTracking = false;
    POINT thumbDragStart{};
    bool toggleThumbnailModeRequested = false;
    bool openSelectedThumbRequested = false;
    bool thumbGridDirty = false;
    bool thumbQueueDirty = false;
    uint64_t thumbFolderGen = 0;
    uint64_t thumbLruTick = 0;
    std::vector<std::filesystem::path> thumbFiles;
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
    bool toggleFullscreenRequested = false;
    bool exitFullscreenRequested = false;
    bool suppressResizeRender = false;
    int pendingStep = 0;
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
    ImagePrefetcher prefetcher;
    ThumbCache thumbCache;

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

    std::filesystem::path activeContextFilePath() const {
        if (thumbnailMode) {
            if (thumbSelected < thumbFiles.size()) return thumbFiles[thumbSelected];
            return {};
        }
        return currentFilePath;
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
    }

    PixelRect fittedFullscreenRect() const {
        const int monW = std::max(1, fullscreenMonitor.width);
        const int monH = std::max(1, fullscreenMonitor.height);
        if (!hasLoadedImage || imageWidth <= 0 || imageHeight <= 0) {
            return {0, 0, monW, monH};
        }
        const double scale = std::min(
                static_cast<double>(monW) / static_cast<double>(imageWidth),
                static_cast<double>(monH) / static_cast<double>(imageHeight));
        const int fitW = std::clamp(static_cast<int>(std::lround(imageWidth * scale)), 1, monW);
        const int fitH = std::clamp(static_cast<int>(std::lround(imageHeight * scale)), 1, monH);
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
            if (hasLoadedImage && !quadInScene) {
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

        const int lookaheadRows = 2;
        const int preFirstRow = std::max(0, firstVisibleRow - lookaheadRows);
        const int preLastRow = std::min(std::max(0, m.rows - 1), lastVisibleRow + lookaheadRows);

        thumbLruTick++;
        std::vector<size_t> missingVisible;
        std::vector<size_t> missingLookahead;

        for (int row = preFirstRow; row <= preLastRow; row++) {
            const bool isVisible = (row >= firstVisibleRow && row <= lastVisibleRow);
            const size_t rowStart = static_cast<size_t>(row) * static_cast<size_t>(m.cols);
            const size_t rowEnd = std::min(thumbFiles.size(), rowStart + static_cast<size_t>(m.cols));
            for (size_t idx = rowStart; idx < rowEnd; idx++) {
                if (const auto it = thumbFileToSlot.find(idx); it != thumbFileToSlot.end()) {
                    thumbGpuSlots[it->second].lastUsedTick = thumbLruTick;
                    continue;
                }
                if (thumbFailedIndices.find(idx) != thumbFailedIndices.end()) continue;
                if (isVisible) {
                    missingVisible.push_back(idx);
                } else {
                    missingLookahead.push_back(idx);
                }
            }
        }

        missingVisible.insert(missingVisible.end(), missingLookahead.begin(), missingLookahead.end());
        thumbCache.setPriorityQueue(thumbFolderGen, missingVisible);
        thumbQueueDirty = false;
    }

    bool pollAndUploadCompletedThumbs() {
        if (!thumbnailMode || thumbArrayTexture == nullptr) return false;
        std::vector<CompletedThumb> ready;
        ready.reserve(16);
        if (thumbCache.pollCompleted(ready, 16) == 0) return false;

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
            return;
        }

        if (fullscreen) {
            const PixelRect fit = fittedFullscreenRect();
            const int vpBottom = std::max(0, fbHeight - fit.bottom);
            slot.view->setViewport({fit.left, vpBottom,
                    static_cast<uint32_t>(fit.width()), static_cast<uint32_t>(fit.height())});
            if (quadInScene) {
                auto& transforms = engine->getTransformManager();
                const auto instance = transforms.getInstance(quadEntity);
                transforms.setTransform(instance, mat4f::scaling(float3{1.0f, 1.0f, 1.0f}));
            }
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
        } else if (thumbnailMode && (thumbGridDirty || thumbQueueDirty)) {
            if (thumbQueueDirty) scheduleVisibleThumbnails(fbWidth, fbHeight);
            if (thumbGridDirty) rebuildThumbGridMesh(fbWidth, fbHeight);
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
        if (!shown) {
            updateSlotLayout(active());
            needsRender = true;
        } else if (fullscreen) {
            const WindowRect monRect{
                    fullscreenMonitor.x, fullscreenMonitor.y,
                    fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
            const PixelRect newClip = fittedFullscreenRect();
            if (active().clipRect == newClip && matchesWindowRect(active().hwnd, monRect)) {
                updateSlotLayout(active(), monRect.width, monRect.height);
                DwmFlush();
                flushed = renderSlot(active(), true, false);
            } else {
                flushed = swapToStandby(monRect, newClip);
            }
        } else if (resizeWindow) {
            const MonitorBounds monitor = monitorForWindow(activeWindow());
            const WindowRect targetRect = centeredWindowRect(imageWidth, imageHeight, monitor);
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
        thumbnailMode = false;
        uploadDecodedImage(decoded, utf8FromPath(filePath), resizeWindow);
        updateWindowTitle(currentFilePath);
        if (updateFolderIndex) {
            folderIndex.setCurrentFile(currentFilePath);
        }
        prefetcher.requestNeighbors();
        return true;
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

    void enterThumbnailMode() {
        if (thumbnailMode || activeWindow() == nullptr) return;
        ensureThumbResourcesInitialized();

        const MonitorBounds monitor = fullscreen ? fullscreenMonitor : monitorForWindow(activeWindow());
        fullscreen = false;
        thumbnailMode = true;

        std::vector<std::filesystem::path> files = folderIndex.allFiles();
        const size_t currentIdx = folderIndex.currentIndex();
        if (files != thumbFiles) {
            thumbFolderGen++;
            thumbFiles = std::move(files);
            thumbFileToSlot.clear();
            thumbFailedIndices.clear();
            for (ThumbGpuSlot& gpuSlot : thumbGpuSlots) {
                gpuSlot.occupied = false;
            }
            thumbCache.setFolder(thumbFolderGen, thumbFiles);
        }

        thumbSelected = thumbFiles.empty() ? 0 : std::min(currentIdx, thumbFiles.size() - 1);
        if (thumbSelected < thumbFiles.size()) {
            updateWindowTitle(thumbFiles[thumbSelected]);
        }

        const WindowRect targetRect = centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout);
        thumbScrollY = 0.0;
        ensureSelectedThumbVisible(targetRect.width, targetRect.height);
        rebuildThumbGridMesh(targetRect.width, targetRect.height);
        setSceneMode(true);
        swapToStandby(targetRect, std::nullopt);
    }

    void exitThumbnailModeAndOpenSelected() {
        if (!thumbnailMode) return;
        if (thumbSelected < thumbFiles.size()) {
            const std::optional<std::filesystem::path> chosen = folderIndex.selectIndex(thumbSelected);
            if (chosen.has_value()) {
                if (loadImage(*chosen, true, false)) return;
            }
        }
        // Fallback if no images exist in folder or selected failed to decode.
        thumbnailMode = false;
        setSceneMode(false);
        const MonitorBounds monitor = monitorForWindow(activeWindow());
        const int contentW = (hasLoadedImage && imageWidth > 0) ? imageWidth : DEFAULT_WINDOW_WIDTH;
        const int contentH = (hasLoadedImage && imageHeight > 0) ? imageHeight : DEFAULT_WINDOW_HEIGHT;
        const WindowRect rect = centeredWindowRect(contentW, contentH, monitor);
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
            const ptrdiff_t pageStep = static_cast<ptrdiff_t>(m.visibleRows) * m.cols;
            idx = std::clamp<ptrdiff_t>(idx + static_cast<ptrdiff_t>(page) * pageStep, 0, maxIdx);
            moved = true;
        }
        if (moved) {
            selectThumbnailIndex(static_cast<size_t>(idx), true);
        }
    }

    void openDirectoryInThumbnails(const std::filesystem::path& dirPath) {
        const std::filesystem::path cleanDir = stripTrailingSeparators(dirPath);
        FolderIndex probe;
        probe.setDirectory(cleanDir);
        std::vector<std::filesystem::path> files = probe.allFiles();
        if (files.empty()) {
            showUserMessage("No supported images found in folder: " + utf8FromPath(cleanDir), true);
            return;
        }
        folderIndex.setDirectory(cleanDir);
        if (thumbnailMode) {
            thumbFolderGen++;
            thumbFiles = std::move(files);
            thumbFileToSlot.clear();
            thumbFailedIndices.clear();
            for (ThumbGpuSlot& gpuSlot : thumbGpuSlots) {
                gpuSlot.occupied = false;
            }
            thumbCache.setFolder(thumbFolderGen, thumbFiles);
            thumbSelected = 0;
            updateWindowTitle(thumbFiles[0]);
            const MonitorBounds monitor = monitorForWindow(activeWindow());
            const WindowRect targetRect = centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout);
            thumbScrollY = 0.0;
            ensureSelectedThumbVisible(targetRect.width, targetRect.height);
            rebuildThumbGridMesh(targetRect.width, targetRect.height);
            swapToStandby(targetRect, std::nullopt);
            return;
        }
        enterThumbnailMode();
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

    void enterFullscreen() {
        if (fullscreen || activeWindow() == nullptr) return;
        if (thumbnailMode) {
            exitThumbnailModeAndOpenSelected();
        }
        fullscreenMonitor = monitorForWindow(activeWindow());
        fullscreen = true;
        const WindowRect monRect{
                fullscreenMonitor.x, fullscreenMonitor.y,
                fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
        swapToStandby(monRect, fittedFullscreenRect());
    }

    void exitFullscreen() {
        if (!fullscreen || activeWindow() == nullptr) return;
        fullscreen = false;
        const int contentW = (hasLoadedImage && imageWidth > 0) ? imageWidth : DEFAULT_WINDOW_WIDTH;
        const int contentH = (hasLoadedImage && imageHeight > 0) ? imageHeight : DEFAULT_WINDOW_HEIGHT;
        const WindowRect rect = centeredWindowRect(contentW, contentH, fullscreenMonitor);
        swapToStandby(rect, std::nullopt);
    }

    void showContextMenu(const POINT screenPos) {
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

        const std::filesystem::path targetPath = activeContextFilePath();
        const bool hasFile = !targetPath.empty();
        const UINT fileFlags = MF_STRING | (hasFile ? MF_ENABLED : MF_GRAYED);
        const UINT thumbFlags = MF_STRING | (thumbnailMode ? MF_CHECKED : MF_UNCHECKED);

        HMENU menu = CreatePopupMenu();
        if (menu == nullptr) return;
        AppendMenuW(menu, fileFlags, CMD_COPY_FILENAME, L"Copy Filename");
        AppendMenuW(menu, fileFlags, CMD_COPY_PATH, L"Copy Path");
        AppendMenuW(menu, fileFlags, CMD_COPY_IMAGE, L"Copy Image");
        AppendMenuW(menu, fileFlags, CMD_OPEN_FOLDER, L"Open Folder");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, thumbFlags, CMD_THUMBNAILS, L"Thumbnails");

        SetForegroundWindow(hwnd);
        const UINT chosen = static_cast<UINT>(TrackPopupMenu(
                menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
                screenPos.x, screenPos.y, 0, hwnd, nullptr));
        DestroyMenu(menu);

        switch (chosen) {
            case CMD_COPY_FILENAME:
                if (hasFile) {
                    copyTextToClipboard(hwnd, resolveFullPath(targetPath).filename().wstring());
                }
                break;
            case CMD_COPY_PATH:
                if (hasFile) {
                    copyTextToClipboard(hwnd, resolveFullPath(targetPath).wstring());
                }
                break;
            case CMD_COPY_IMAGE:
                if (hasFile) {
                    copyImageToClipboard(hwnd, targetPath);
                }
                break;
            case CMD_OPEN_FOLDER:
                if (hasFile) {
                    openFolderSelectingFile(targetPath);
                }
                break;
            case CMD_THUMBNAILS:
                if (thumbnailMode) {
                    exitThumbnailModeAndOpenSelected();
                } else {
                    enterThumbnailMode();
                }
                break;
            default:
                break;
        }
    }

    void destroy() {
        folderIndex.stop();
        prefetcher.stop();
        thumbCache.stop();
        if (engine != nullptr) {
            engine->flushAndWait();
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

LRESULT CALLBACK ownerWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_CLOSE) {
        if (activeApp != nullptr) {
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
    if (msg == WM_NCHITTEST) {
        if (activeApp != nullptr && activeApp->fullscreen) {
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
    if (msg == WM_NCRBUTTONDOWN) {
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
    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_Q) {
            app->closeRequested = true;
            return;
        }
        if (key == GLFW_KEY_T) {
            app->toggleThumbnailModeRequested = true;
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
        if (app->thumbnailMode && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER || key == GLFW_KEY_SPACE)) {
            app->openSelectedThumbRequested = true;
            return;
        }
    }
    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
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
    if (app == nullptr || !app->thumbnailMode || window != app->activeWindow()) return;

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
    if (app == nullptr || !app->thumbnailMode || window != app->activeWindow()) return;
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
        app->pendingDropPath = pathFromUtf8(paths[0]);
    }
}

void run(StartupTarget target) {
    if (!glfwInit()) throw std::runtime_error("GLFW could not be started");

    ViewerApp app;
    activeApp = &app;

    try {
        const MonitorBounds primary = boundsOfMonitor(glfwGetPrimaryMonitor());
        WindowRect initialRect = target.isDirectory
                ? centeredThumbWindowRect(target.folderFiles.size(), primary, app.thumbLayout)
                : centeredWindowRect(target.image.width, target.image.height, primary);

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

        app.prefetcher.start(app.folderIndex);

        if (target.isDirectory) {
            app.ensureThumbResourcesInitialized();
            app.thumbnailMode = true;
            app.thumbFolderGen = 1;
            app.thumbFiles = std::move(target.folderFiles);
            app.thumbSelected = 0;
            app.thumbScrollY = 0.0;
            app.folderIndex.setDirectory(target.path);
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
            app.prefetcher.requestNeighbors();
            app.updateSlotLayout(app.active(), initialRect.width, initialRect.height);
            app.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/true);
        }

        while (!app.closeRequested &&
               !glfwWindowShouldClose(app.slots[0].window) &&
               !glfwWindowShouldClose(app.slots[1].window)) {
            if (std::exchange(app.pendingContextMenu, false)) {
                app.showContextMenu(app.pendingContextMenuPos);
            }
            if (std::exchange(app.toggleThumbnailModeRequested, false)) {
                if (app.thumbnailMode) {
                    app.exitThumbnailModeAndOpenSelected();
                } else {
                    app.enterThumbnailMode();
                }
            }
            if (std::exchange(app.openSelectedThumbRequested, false)) {
                app.exitThumbnailModeAndOpenSelected();
            }
            if (std::exchange(app.toggleFullscreenRequested, false)) {
                if (app.fullscreen) {
                    app.exitFullscreen();
                } else {
                    app.enterFullscreen();
                }
            }
            if (std::exchange(app.exitFullscreenRequested, false)) {
                app.exitFullscreen();
            }
            if (!app.pendingDropPath.empty()) {
                const std::filesystem::path dropped = std::exchange(app.pendingDropPath, {});
                app.handleDroppedPath(dropped);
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
        target.folderFiles = probe.allFiles();
        if (target.folderFiles.empty()) {
            showUserMessage("No supported images found in folder: " + utf8FromPath(cleanTarget), true);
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
