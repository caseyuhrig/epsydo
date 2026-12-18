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
//   Esc                              Quit (Image View) / return to Image View (Thumbnail View)
//   Q                                Close

#include "favorites.h"
#include "folder_index.h"
#include "folder_watcher.h"
#include "image_io.h"
#include "install.h"
#include "metadata.h"
#include "platform.h"
#include "settings.h"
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

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <random>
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

constexpr uint8_t HUD_MATERIAL[] = {
#include "hud_material.inc"
};

constexpr char LOG_FILENAME[] = "epsydo.log";
constexpr char PREV_LOG_FILENAME[] = "epsydo.prev.log";
constexpr uintmax_t MAX_LOG_FILE_BYTES = 2 * 1024 * 1024;
constexpr size_t RECENT_LOG_RING_LIMIT = 80;

constexpr int DEFAULT_WINDOW_WIDTH = 800;
constexpr int DEFAULT_WINDOW_HEIGHT = 600;
constexpr int MIN_WINDOW_SIZE = 64;
constexpr double MAX_FIT_SCREEN_FRACTION = 0.80;
// One extra row below the monitor prevents OS compositors from promoting a monitor-sized
// borderless window into exclusive fullscreen.
constexpr int WINDOW_ROWS_BELOW_MONITOR = 1;

// Dark neutral background shown behind transparent images, letterbox margins, and thumbnail grid.
constexpr float CLEAR_SRGB = 0.08f;
constexpr float CLEAR_LINEAR = 0.007f;

// Thumbnail grid GPU cache sizing & runtime-configurable layout (borders/insets default to 0).
// 1022 dynamic LRU layers keep ~15-25 full pages resident in VRAM; the final 2 layers hold
// reusable "Rendering..." and "Unavailable" placeholders drawn in the same single draw call.
constexpr uint32_t THUMB_GPU_SLOTS = 1024;
constexpr uint32_t THUMB_DYNAMIC_SLOTS = THUMB_GPU_SLOTS - 2;
constexpr uint32_t THUMB_LOADING_LAYER = THUMB_GPU_SLOTS - 2;
constexpr uint32_t THUMB_FAILED_LAYER = THUMB_GPU_SLOTS - 1;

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

enum class ViewSizeMode {
    Fit80,       // Scale up or down maintaining aspect ratio to fill 80% of monitor (default)
    Fullscreen,  // Monitor-sized borderless fullscreen'ish mode with transparent margins
    Actual,      // Normal 1:1 pixel size (clamped to monitor if larger)
};

enum class LogLevel {
    Info,
    Warn,
    Error,
    Fatal,
};

const char* logLevelLabel(const LogLevel level) {
    switch (level) {
        case LogLevel::Info: return "INFO";
        case LogLevel::Warn: return "WARN";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Fatal: return "FATAL";
    }
    return "INFO";
}

std::mutex logMutex;
std::deque<std::string> recentLogLines;
std::atomic_flag fatalReported = ATOMIC_FLAG_INIT;

std::filesystem::path epsydoLogPath() {
    return platform::epsydoLogDir() / LOG_FILENAME;
}

std::filesystem::path epsydoPrevLogPath() {
    return platform::epsydoLogDir() / PREV_LOG_FILENAME;
}

std::filesystem::path epsydoStderrLogPath() {
    static const std::filesystem::path path =
            platform::epsydoLogDir() / ("epsydo_stderr_pid" + std::to_string(platform::currentProcessId()) + ".log");
    return path;
}

std::ofstream& openAppLogStreamLocked() {
    static bool initialized = false;
    static std::ofstream file;
    if (!initialized) {
        initialized = true;
        const std::filesystem::path logPath = epsydoLogPath();
        std::error_code ec;
        if (std::filesystem::exists(logPath, ec) && !ec) {
            const uintmax_t sz = std::filesystem::file_size(logPath, ec);
            if (!ec && sz >= MAX_LOG_FILE_BYTES) {
                const std::filesystem::path prevPath = epsydoPrevLogPath();
                std::filesystem::remove(prevPath, ec);
                ec.clear();
                std::filesystem::rename(logPath, prevPath, ec);
            }
        }
        file.open(logPath, std::ios::app);
    }
    return file;
}

void logLine(const LogLevel level, const std::string& message) {
    const std::string formatted = "[" + platform::formatLocalTimestamp(false) + "] [pid:"
            + std::to_string(platform::currentProcessId()) + " tid:"
            + std::to_string(platform::currentThreadId()) + "] ["
            + logLevelLabel(level) + "] " + message;

    const std::lock_guard<std::mutex> lock(logMutex);
    recentLogLines.push_back(formatted);
    while (recentLogLines.size() > RECENT_LOG_RING_LIMIT) {
        recentLogLines.pop_front();
    }
    std::ofstream& file = openAppLogStreamLocked();
    if (file) {
        file << formatted << std::endl;
    }
}

void log(const std::string& line) {
    logLine(LogLevel::Info, line);
}

void logWarn(const std::string& line) {
    logLine(LogLevel::Warn, line);
}

void logError(const std::string& line) {
    logLine(LogLevel::Error, line);
}

void logFatal(const std::string& line) {
    logLine(LogLevel::Fatal, line);
}

std::vector<std::string> snapshotRecentLogLines() {
    const std::lock_guard<std::mutex> lock(logMutex);
    return std::vector<std::string>(recentLogLines.begin(), recentLogLines.end());
}

void logMultilineBlock(const LogLevel level, const std::string& header, const std::string& body) {
    logLine(level, header);
    std::istringstream in(body);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) {
            logLine(level, "  " + line);
        }
    }
}

void flushCapturedStderrToLog() {
    const std::string captured = platform::finishStderrCapture(epsydoStderrLogPath());
    if (!captured.empty()) {
        logMultilineBlock(LogLevel::Warn, "Captured stderr output:", captured);
    }
}

std::filesystem::path writeStandaloneCrashReport(
        const platform::CrashContext& ctx,
        const std::string& capturedStderr,
        const std::vector<std::string>& breadcrumbs) {
    const std::filesystem::path dir = platform::epsydoLogDir();
    std::string stem;
    if (!ctx.dumpPath.empty()) {
        stem = ctx.dumpPath.stem().string();
    } else {
        stem = "crash-" + platform::formatLocalTimestamp(true)
                + "-pid" + std::to_string(platform::currentProcessId());
    }
    const std::filesystem::path reportPath = dir / (stem + ".log");
    std::ofstream out(reportPath, std::ios::trunc);
    if (!out) return {};

    out << "epsydo crash report\n";
    out << "===================\n";
    out << "Timestamp: " << platform::formatLocalTimestamp(false) << "\n";
    out << "Build: " << __DATE__ << " " << __TIME__ << "\n";
    out << "Process ID: " << platform::currentProcessId() << "\n";
    out << "Thread ID: " << platform::currentThreadId() << "\n";
    out << "Reason: " << ctx.reason << "\n";
    if (!ctx.dumpPath.empty()) {
        out << "Minidump: " << utf8FromPath(ctx.dumpPath) << "\n";
    }
    out << "\n";
    if (!ctx.details.empty()) {
        out << "--- Crash Details ---\n" << ctx.details;
        if (ctx.details.back() != '\n') out << "\n";
        out << "\n";
    }
    if (!capturedStderr.empty()) {
        out << "--- Captured stderr ---\n" << capturedStderr << "\n\n";
    }
    if (!breadcrumbs.empty()) {
        out << "--- Recent Log Breadcrumbs ---\n";
        for (const std::string& line : breadcrumbs) {
            out << line << "\n";
        }
    }
    out.flush();
    return reportPath;
}

void reportFatalCrash(const platform::CrashContext& rawCtx) {
    if (fatalReported.test_and_set()) return;

    platform::CrashContext ctx = rawCtx;
    const std::string capturedStderr = platform::readCapturedStderr(epsydoStderrLogPath());
    if (ctx.reason.empty()) {
        ctx.reason = !capturedStderr.empty() ? capturedStderr : "Fatal error";
    }

    const std::vector<std::string> breadcrumbs = snapshotRecentLogLines();
    const std::filesystem::path reportPath = writeStandaloneCrashReport(ctx, capturedStderr, breadcrumbs);

    logFatal("Stopped: " + ctx.reason);
    if (!ctx.details.empty()) {
        logMultilineBlock(LogLevel::Fatal, "Crash details:", ctx.details);
    }
    if (!capturedStderr.empty() && capturedStderr != ctx.reason) {
        logMultilineBlock(LogLevel::Fatal, "Captured stderr:", capturedStderr);
    }
    if (!reportPath.empty()) {
        logFatal("Crash report saved to: " + utf8FromPath(reportPath));
    }
    if (!ctx.dumpPath.empty()) {
        logFatal("Crash minidump saved to: " + utf8FromPath(ctx.dumpPath));
    }

    std::string uiMessage = ctx.reason;
    if (!capturedStderr.empty() && uiMessage.find(capturedStderr) == std::string::npos) {
        uiMessage += "\n\n" + capturedStderr;
    }
    if (!reportPath.empty()) {
        uiMessage += "\n\nCrash log: " + utf8FromPath(reportPath);
    }
    if (!ctx.dumpPath.empty()) {
        uiMessage += "\nMinidump: " + utf8FromPath(ctx.dumpPath);
    }

    const bool wroteConsole = platform::writeConsole("\nepsydo stopped:\n" + uiMessage);
    if (!wroteConsole) {
        platform::showMessageDialog(nullptr, "epsydo stopped", uiMessage, true);
    }
}

void reportFatalException(const char* rawMessage, const char* sourceTag = "Exception") {
    platform::CrashContext ctx;
    const std::string baseName = "crash-" + platform::formatLocalTimestamp(true)
            + "-pid" + std::to_string(platform::currentProcessId());
    ctx.reason = (rawMessage != nullptr && *rawMessage != '\0') ? rawMessage : "";
    std::ostringstream details;
    details << "Source: " << (sourceTag != nullptr ? sourceTag : "Exception") << "\n";
    details << "Process ID: " << platform::currentProcessId() << "\n";
    details << "Thread ID: " << platform::currentThreadId() << "\n";
    details << "Stack trace:\n" << platform::captureCurrentStackTrace(2);
    ctx.details = details.str();
    ctx.dumpPath = platform::writeCrashMiniDump(platform::epsydoLogDir(), baseName);
    reportFatalCrash(ctx);
}

void onGlfwError(const int code, const char* description) {
    logError("GLFW error " + std::to_string(code) + ": " + (description != nullptr ? description : "<null>"));
}

void onFilamentPanic(void*, const utils::Panic& panic) {
    reportFatalException(panic.what(), "Filament Panic");
    std::_Exit(1);
}

void onTerminate() {
    const std::exception_ptr current = std::current_exception();
    if (current) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& error) {
            reportFatalException(error.what(), "std::terminate (std::exception)");
            std::_Exit(1);
        } catch (...) {
            reportFatalException("Uncaught non-standard C++ exception", "std::terminate");
            std::_Exit(1);
        }
    }
    reportFatalException("Unhandled termination", "std::terminate");
    std::_Exit(1);
}

struct CommandLineOptions {
    bool install = false;
    bool uninstall = false;
    std::filesystem::path imagePath;
};

void showUserMessage(const std::string& message, const bool isError) {
    const bool wroteConsole = platform::writeConsole(message);
    if (!wroteConsole) {
        platform::showMessageDialog(nullptr, "epsydo", message, isError);
    }
}

std::filesystem::path stripTrailingSeparators(const std::filesystem::path& input) {
    std::string raw = utf8FromPath(input);
    while (raw.size() > 1 && (raw.back() == '\\' || raw.back() == '/')) {
        // Keep drive roots like "C:\" intact.
        if (raw.size() == 3 && raw[1] == ':') break;
        raw.pop_back();
    }
    return pathFromUtf8(raw);
}

struct StartupTarget {
    bool isDirectory = false;
    std::filesystem::path path;
    LoadedImage image;
    std::vector<std::filesystem::path> folderDirs;
    std::vector<std::filesystem::path> folderFiles;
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
            options.imagePath = pathFromUtf8(arg);
        }
    }
    return options;
}

bool copyImageToClipboard(GLFWwindow* window, const std::filesystem::path& filePath) {
    LoadedImage image = decodeImageFile(filePath);
    if (image.pixels == nullptr || image.width <= 0 || image.height <= 0) {
        log(image.error);
        return false;
    }
    return platform::copyRgbaImageToClipboard(window, image.pixels, image.width, image.height);
}

std::vector<uint8_t> renderEmptyFolderCardRgba(const int width, const int height) {
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 255);
    for (int y = 0; y < height; y++) {
        const bool isBorderY = (y == 0 || y == height - 1);
        for (int x = 0; x < width; x++) {
            const bool isBorder = isBorderY || x == 0 || x == width - 1;
            const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
            rgba[o + 0] = isBorder ? 52 : 20;
            rgba[o + 1] = isBorder ? 54 : 20;
            rgba[o + 2] = isBorder ? 60 : 22;
            rgba[o + 3] = 255;
        }
    }
    platform::drawCenteredTextOnRgba(
            rgba.data(), width, height,
            24, height / 2 - 36, width - 24, height / 2 + 2,
            "No images in this folder", 26, true, 236, 239, 244, false);
    platform::drawCenteredTextOnRgba(
            rgba.data(), width, height,
            24, height / 2 + 8, width - 24, height / 2 + 40,
            "Drop an image or folder, press Backspace to go up, or Q to close",
            15, false, 152, 158, 168, false);
    return rgba;
}

bool pathsEqual(const std::filesystem::path& a, const std::filesystem::path& b) {
    if (a.empty() || b.empty()) return false;
    return FavoritesStore::normalizeKey(a) == FavoritesStore::normalizeKey(b);
}

std::string formatBytes(const uint64_t bytes) {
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
    return buf;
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

using WindowRect = platform::Rect;
using PixelRect = platform::PixelRect;

platform::Rect toPlatformRect(const MonitorBounds& m) {
    return {m.x, m.y, m.width, m.height};
}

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

    void requestStop() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            generation_++;
        }
        cv_.notify_all();
    }

    void stop() {
        requestStop();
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
        platform::setCurrentThreadLowPriority();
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

                LoadedImage decoded = decodeImageFile(target, /*decodeAnimation=*/true);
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
    int index = 0;
    GLFWwindow* window = nullptr;
    filament::SwapChain* swapChain = nullptr;
    filament::Renderer* renderer = nullptr;
    filament::View* view = nullptr;
    int viewportWidth = 0;
    int viewportHeight = 0;
};

struct ViewerApp {
    platform::WindowHost windowHost;
    std::string currentTitle = "epsydo";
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

    // HUD / auto-fading toast pill overlay rendering resources.
    filament::Material* hudMaterial = nullptr;
    filament::MaterialInstance* hudMaterialInstance = nullptr;
    filament::Texture* hudTexture = nullptr;
    filament::VertexBuffer* hudVertexBuffer = nullptr;
    filament::IndexBuffer* hudIndexBuffer = nullptr;
    utils::Entity hudEntity;
    bool hudBuilt = false;
    bool hudInScene = false;
    bool hudPinned = false;
    std::string toastText;
    std::chrono::steady_clock::time_point toastExpiresAt{};
    std::string lastRenderedHudText;
    int lastHudVpW = 0;
    int lastHudVpH = 0;
    float lastHudOpacity = -1.0f;

    // Image view transform (Zoom & Pan + non-destructive Rotate & Flip).
    double zoomLevel = 1.0;
    double panPxX = 0.0;
    double panPxY = 0.0;
    bool panningImage = false;
    double panLastCursorX = 0.0;
    double panLastCursorY = 0.0;
    int viewRotationQuad = 0;  // 0, 1, 2, 3 -> 0/90/180/270 deg CW
    bool viewFlipH = false;
    bool viewFlipV = false;

    // Animated GIF / WebP playback state.
    std::optional<LoadedAnimation> activeAnimation;
    size_t animFrameIndex = 0;
    bool animPaused = false;
    std::chrono::steady_clock::time_point nextAnimFrameTime{};

    // Slideshow state.
    bool slideshowActive = false;
    int slideshowIntervalMs = 4000;
    bool slideshowShuffle = false;
    std::chrono::steady_clock::time_point nextSlideshowTime{};
    std::vector<std::filesystem::path> slideshowOrder;
    size_t slideshowPos = 0;

    // Thumbnail mode state.
    ThumbLayout thumbLayout;
    bool thumbnailMode = false;
    bool thumbFavoritesOnly = false;
    bool toggleThumbnailModeRequested = false;
    bool openSelectedThumbRequested = false;
    bool parentFolderRequested = false;
    bool cycleSortRequested = false;
    bool toggleFavoriteRequested = false;
    bool moveFavoritesRequested = false;
    bool toggleInfoRequested = false;
    bool deleteRequested = false;
    bool renameRequested = false;
    bool copyImageRequested = false;
    bool copyPathRequested = false;
    bool toggleFavoritesFilterRequested = false;
    bool toggleHudRequested = false;
    bool toggleSlideshowRequested = false;
    bool toggleAnimPauseRequested = false;
    int pendingAnimFrameStep = 0;
    bool resetZoomRequested = false;
    int pendingRotateDelta = 0;
    bool flipHRequested = false;
    bool flipVRequested = false;
    int pendingThumbSizeDelta = 0;
    double pendingImageZoomFactor = 1.0;
    double pendingImageZoomCursorX = 0.0;
    double pendingImageZoomCursorY = 0.0;
    bool hasPendingImageZoom = false;

    // Active background transfer/scan state.
    bool transferInProgress = false;
    std::atomic<bool> moveCancelRequested{false};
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
    bool displayChangedRequested = false;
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
    int pendingContextMenuX = 0;
    int pendingContextMenuY = 0;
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
        std::string title = "epsydo";
        if (!filePath.empty()) {
            const std::string filename = utf8FromPath(resolveFullPath(filePath).filename());
            if (!filename.empty()) title = filename;
        }
        currentTitle = std::move(title);
        windowHost.setTitle(currentTitle);
        if (windowHost.isMetadataWindowOpen()) {
            refreshMetadataWindow();
        }
    }

    void resetCursorIdle(const bool unhide = true) {
        windowHost.resetCursorIdle(activeSlot, unhide);
    }

    void updateCursorAutoHide() {
        windowHost.updateCursorAutoHide(activeSlot, !thumbnailMode);
    }

    bool useMonitorBackdropWindow() const {
        return !thumbnailMode && !showingEmptyMessage && (fullscreen || blackBackground);
    }

    int effectiveImageWidth() const {
        return (viewRotationQuad % 2 != 0) ? imageHeight : imageWidth;
    }

    int effectiveImageHeight() const {
        return (viewRotationQuad % 2 != 0) ? imageWidth : imageHeight;
    }

    bool isImageZoomed() const {
        return !thumbnailMode && !showingEmptyMessage && hasLoadedImage && zoomLevel > 1.001;
    }

    void resetImageTransform() {
        zoomLevel = 1.0;
        panPxX = 0.0;
        panPxY = 0.0;
        panningImage = false;
        viewRotationQuad = 0;
        viewFlipH = false;
        viewFlipV = false;
    }

    void saveSettings() const {
        AppSettings s;
        s.sortOrder = (folderIndex.sortOrder() == FolderSortOrder::Name) ? 1 : 0;
        s.thumbCellSize = thumbLayout.cellSize;
        s.viewSizeMode = (viewSizeMode == ViewSizeMode::Fullscreen) ? 1
                : (viewSizeMode == ViewSizeMode::Actual ? 2 : 0);
        s.blackBackground = blackBackground;
        s.slideshowIntervalMs = slideshowIntervalMs;
        s.slideshowShuffle = slideshowShuffle;
        s.hudPinned = hudPinned;
        SettingsStore::save(s);
    }

    void showToast(const std::string& text, const int durationMs = 1500) {
        if (text.empty()) return;
        toastText = text;
        toastExpiresAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(durationMs);
        needsRender = true;
    }

    bool selectFolderIndexByPath(const std::filesystem::path& path) {
        if (path.empty()) return false;
        const std::vector<std::filesystem::path> files = folderIndex.allFiles();
        for (size_t i = 0; i < files.size(); i++) {
            if (pathsEqual(files[i], path)) {
                folderIndex.selectIndex(i);
                return true;
            }
        }
        return false;
    }

    void stopSlideshow(const bool notify = false) {
        if (!slideshowActive) return;
        slideshowActive = false;
        slideshowOrder.clear();
        slideshowPos = 0;
        if (notify) showToast("Slideshow: OFF");
    }

    void rebuildSlideshowOrder() {
        slideshowOrder = folderIndex.allFiles();
        slideshowPos = 0;
        if (slideshowOrder.size() <= 1) return;
        if (slideshowShuffle) {
            std::random_device rd;
            std::mt19937 rng(rd());
            std::shuffle(slideshowOrder.begin(), slideshowOrder.end(), rng);
            // Put current image first so the very next step advances cleanly to a new image.
            for (size_t i = 0; i < slideshowOrder.size(); i++) {
                if (pathsEqual(slideshowOrder[i], currentFilePath)) {
                    std::swap(slideshowOrder[0], slideshowOrder[i]);
                    break;
                }
            }
        } else {
            for (size_t i = 0; i < slideshowOrder.size(); i++) {
                if (pathsEqual(slideshowOrder[i], currentFilePath)) {
                    slideshowPos = i;
                    break;
                }
            }
        }
    }

    void toggleSlideshow() {
        if (showingEmptyMessage) return;
        if (slideshowActive) {
            stopSlideshow(true);
            return;
        }
        if (thumbnailMode) {
            exitThumbnailModeAndOpenSelected();
        }
        if (folderIndex.imageCount() <= 1) {
            showToast("Need at least 2 images for slideshow");
            return;
        }
        slideshowActive = true;
        rebuildSlideshowOrder();
        nextSlideshowTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(slideshowIntervalMs);
        const int secs = std::max(1, slideshowIntervalMs / 1000);
        showToast("Slideshow: ON (" + std::to_string(secs) + "s" + (slideshowShuffle ? ", Shuffle" : "") + ")");
        log("Slideshow: ON (" + std::to_string(secs) + "s" + (slideshowShuffle ? ", shuffle" : "") + ")");
    }

    void setSlideshowInterval(const int ms) {
        slideshowIntervalMs = std::clamp(ms, 500, 60000);
        if (slideshowActive) {
            nextSlideshowTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(slideshowIntervalMs);
        }
        saveSettings();
        showToast("Slideshow interval: " + std::to_string(slideshowIntervalMs / 1000) + "s");
    }

    void toggleSlideshowShuffle() {
        slideshowShuffle = !slideshowShuffle;
        if (slideshowActive) {
            rebuildSlideshowOrder();
        }
        saveSettings();
        showToast(std::string("Slideshow shuffle: ") + (slideshowShuffle ? "ON" : "OFF"));
    }

    void advanceSlideshowIfDue() {
        if (!slideshowActive || thumbnailMode || showingEmptyMessage || transferInProgress) return;
        const auto now = std::chrono::steady_clock::now();
        if (now < nextSlideshowTime) return;
        nextSlideshowTime = now + std::chrono::milliseconds(slideshowIntervalMs);

        if (slideshowShuffle) {
            if (slideshowOrder.size() <= 1) {
                rebuildSlideshowOrder();
                if (slideshowOrder.size() <= 1) {
                    stopSlideshow(false);
                    return;
                }
            }
            for (size_t attempt = 0; attempt < slideshowOrder.size(); attempt++) {
                slideshowPos++;
                if (slideshowPos >= slideshowOrder.size()) {
                    rebuildSlideshowOrder();
                    slideshowPos = (slideshowOrder.size() > 1) ? 1 : 0;
                }
                const std::filesystem::path& nextFile = slideshowOrder[slideshowPos];
                if (selectFolderIndexByPath(nextFile) && loadImage(nextFile, !fullscreen, false)) {
                    return;
                }
            }
        } else {
            navigateFolder(1);
        }
    }

    void uploadAnimationFrame(const size_t frameIdx) {
        if (!activeAnimation.has_value() || imageTexture == nullptr || engine == nullptr) return;
        if (frameIdx >= activeAnimation->frames.size()) return;
        const AnimationFrame& frame = activeAnimation->frames[frameIdx];
        if (frame.rgba.empty()) return;

        auto* copy = new std::vector<uint8_t>(frame.rgba);
        filament::Texture::PixelBufferDescriptor buffer(
                copy->data(),
                copy->size(),
                filament::Texture::Format::RGBA,
                filament::Texture::Type::UBYTE,
                [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
                copy);
        imageTexture->setImage(*engine, 0, std::move(buffer));
        animFrameIndex = frameIdx;
        needsRender = true;
    }

    void advanceAnimationIfDue() {
        if (thumbnailMode || showingEmptyMessage || animPaused || !activeAnimation.has_value() ||
            !activeAnimation->isAnimated()) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now < nextAnimFrameTime) return;
        const size_t nextIdx = (animFrameIndex + 1) % activeAnimation->frames.size();
        uploadAnimationFrame(nextIdx);
        const int delayMs = std::clamp(activeAnimation->frames[nextIdx].delayMs, 16, 10000);
        nextAnimFrameTime = now + std::chrono::milliseconds(delayMs);
    }

    void toggleAnimPause() {
        if (thumbnailMode || showingEmptyMessage || !activeAnimation.has_value() || !activeAnimation->isAnimated()) {
            return;
        }
        animPaused = !animPaused;
        if (!animPaused) {
            const int delayMs = std::clamp(activeAnimation->frames[animFrameIndex].delayMs, 16, 10000);
            nextAnimFrameTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
        }
        showToast(animPaused ? "Animation: Paused" : "Animation: Playing");
    }

    void stepAnimationFrame(const int delta) {
        if (delta == 0 || thumbnailMode || showingEmptyMessage ||
            !activeAnimation.has_value() || !activeAnimation->isAnimated()) {
            return;
        }
        animPaused = true;
        const auto count = static_cast<std::ptrdiff_t>(activeAnimation->frames.size());
        std::ptrdiff_t next = (static_cast<std::ptrdiff_t>(animFrameIndex) + delta) % count;
        if (next < 0) next += count;
        uploadAnimationFrame(static_cast<size_t>(next));
        showToast("Frame " + std::to_string(next + 1) + " / " + std::to_string(count));
    }

    void activeImageViewportSize(const int fbWidth, const int fbHeight, int& vpLeft, int& vpTop, int& vpW, int& vpH) const {
        if (useMonitorBackdropWindow()) {
            if (blackBackground && zoomLevel > 1.001) {
                vpLeft = 0;
                vpTop = 0;
                vpW = std::max(1, fullscreenMonitor.width);
                vpH = std::max(1, fullscreenMonitor.height);
                return;
            }
            const PixelRect fit = fittedImageRectInMonitor();
            vpLeft = fit.left;
            vpTop = fit.top;
            vpW = std::max(1, fit.width());
            vpH = std::max(1, fit.height());
            return;
        }
        vpLeft = 0;
        vpTop = 0;
        vpW = std::max(1, fbWidth);
        vpH = std::max(1, fbHeight);
    }

    void clampPan(const int vpW, const int vpH) {
        const int effW = effectiveImageWidth();
        const int effH = effectiveImageHeight();
        if (effW <= 0 || effH <= 0 || vpW <= 0 || vpH <= 0 || zoomLevel <= 1.001) {
            panPxX = 0.0;
            panPxY = 0.0;
            return;
        }
        const double fitScale = std::min(
                static_cast<double>(vpW) / static_cast<double>(effW),
                static_cast<double>(vpH) / static_cast<double>(effH));
        const double scaledW = static_cast<double>(effW) * fitScale * zoomLevel;
        const double scaledH = static_cast<double>(effH) * fitScale * zoomLevel;
        const double maxPanX = std::max(0.0, (scaledW - static_cast<double>(vpW)) * 0.5);
        const double maxPanY = std::max(0.0, (scaledH - static_cast<double>(vpH)) * 0.5);
        panPxX = std::clamp(panPxX, -maxPanX, maxPanX);
        panPxY = std::clamp(panPxY, -maxPanY, maxPanY);
    }

    void applyImageQuadTransform(const int vpW, const int vpH) {
        if (!quadInScene || imageWidth <= 0 || imageHeight <= 0 || vpW <= 0 || vpH <= 0) return;
        const int effW = effectiveImageWidth();
        const int effH = effectiveImageHeight();
        const double fitScale = std::min(
                static_cast<double>(vpW) / static_cast<double>(effW),
                static_cast<double>(vpH) / static_cast<double>(effH));
        const float halfW = static_cast<float>(0.5 * static_cast<double>(imageWidth) * fitScale);
        const float halfH = static_cast<float>(0.5 * static_cast<double>(imageHeight) * fitScale);

        clampPan(vpW, vpH);

        constexpr float HALF_PI = 1.5707963267948966f;
        const float rotAngle = -static_cast<float>(viewRotationQuad) * HALF_PI;
        const float flipX = viewFlipH ? -1.0f : 1.0f;
        const float flipY = viewFlipV ? -1.0f : 1.0f;
        const float z = static_cast<float>(zoomLevel);

        const mat4f toNdc = mat4f::scaling(float3{2.0f / static_cast<float>(vpW), 2.0f / static_cast<float>(vpH), 1.0f});
        const mat4f panM = mat4f::translation(float3{static_cast<float>(panPxX), static_cast<float>(-panPxY), 0.0f});
        const mat4f zoomM = mat4f::scaling(float3{z, z, 1.0f});
        const mat4f rotM = mat4f::rotation(rotAngle, float3{0.0f, 0.0f, 1.0f});
        const mat4f flipM = mat4f::scaling(float3{flipX, flipY, 1.0f});
        const mat4f sizeM = mat4f::scaling(float3{halfW, halfH, 1.0f});

        auto& transforms = engine->getTransformManager();
        const auto instance = transforms.getInstance(quadEntity);
        transforms.setTransform(instance, toNdc * panM * zoomM * rotM * flipM * sizeM);
    }

    void zoomImageAt(const double factor, const double clientX, const double clientY) {
        if (thumbnailMode || showingEmptyMessage || !hasLoadedImage || activeWindow() == nullptr) return;
        const int fbW = active().viewportWidth;
        const int fbH = active().viewportHeight;
        if (fbW <= 0 || fbH <= 0) return;

        int vpLeft = 0, vpTop = 0, vpW = fbW, vpH = fbH;
        activeImageViewportSize(fbW, fbH, vpLeft, vpTop, vpW, vpH);

        const double oldZoom = zoomLevel;
        double newZoom = std::clamp(oldZoom * factor, 0.25, 16.0);
        if (std::abs(newZoom - 1.0) < 0.04 && ((oldZoom < 1.0 && factor > 1.0) || (oldZoom > 1.0 && factor < 1.0))) {
            newZoom = 1.0;
        }
        if (std::abs(newZoom - oldZoom) < 1e-4) return;

        const double cursorRelX = (clientX - static_cast<double>(vpLeft)) - static_cast<double>(vpW) * 0.5;
        const double cursorRelY = (clientY - static_cast<double>(vpTop)) - static_cast<double>(vpH) * 0.5;
        const double ratio = newZoom / oldZoom;
        panPxX = cursorRelX - (cursorRelX - panPxX) * ratio;
        panPxY = cursorRelY - (cursorRelY - panPxY) * ratio;
        zoomLevel = newZoom;
        if (zoomLevel <= 1.001) {
            panPxX = 0.0;
            panPxY = 0.0;
            panningImage = false;
        }
        updateSlotLayout(active(), fbW, fbH);
        needsRender = true;
        showToast("Zoom: " + std::to_string(static_cast<int>(std::lround(zoomLevel * 100.0))) + "%");
    }

    void resetZoom() {
        if (thumbnailMode || showingEmptyMessage || !hasLoadedImage) return;
        zoomLevel = 1.0;
        panPxX = 0.0;
        panPxY = 0.0;
        panningImage = false;
        updateSlotLayout(active(), active().viewportWidth, active().viewportHeight);
        needsRender = true;
        showToast("Zoom: 100%");
    }

    void applyTransformChange(const std::string& toastMsg, const bool dimsChanged) {
        if (thumbnailMode || showingEmptyMessage || !hasLoadedImage || activeWindow() == nullptr) return;
        if (dimsChanged) {
            zoomLevel = 1.0;
            panPxX = 0.0;
            panPxY = 0.0;
            panningImage = false;
        }
        if (dimsChanged && shown && !useMonitorBackdropWindow()) {
            const MonitorBounds monitor = monitorForWindow(activeWindow());
            const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                    ? ViewSizeMode::Actual
                    : ViewSizeMode::Fit80;
            const WindowRect rect = windowRectForImage(effectiveImageWidth(), effectiveImageHeight(), monitor, nonFsMode);
            swapToStandby(rect, std::nullopt);
        } else if (dimsChanged && shown && useMonitorBackdropWindow() && !blackBackground) {
            const WindowRect monRect{
                    fullscreenMonitor.x, fullscreenMonitor.y,
                    fullscreenMonitor.width, fullscreenMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
            swapToStandby(monRect, fittedImageRectInMonitor());
        } else {
            updateSlotLayout(active(), active().viewportWidth, active().viewportHeight);
            needsRender = true;
        }
        showToast(toastMsg);
    }

    void rotateImage(const int deltaQuad) {
        if (thumbnailMode || showingEmptyMessage || !hasLoadedImage) return;
        viewRotationQuad = (viewRotationQuad + deltaQuad % 4 + 4) % 4;
        const int deg = viewRotationQuad * 90;
        applyTransformChange(deg == 0 ? "Rotation: 0\xC2\xB0" : ("Rotated " + std::to_string(deg) + "\xC2\xB0"),
                (deltaQuad % 2) != 0);
    }

    void flipImage(const bool horizontal) {
        if (thumbnailMode || showingEmptyMessage || !hasLoadedImage) return;
        if (horizontal) {
            viewFlipH = !viewFlipH;
            applyTransformChange(viewFlipH ? "Flipped Horizontal" : "Unflipped Horizontal", false);
        } else {
            viewFlipV = !viewFlipV;
            applyTransformChange(viewFlipV ? "Flipped Vertical" : "Unflipped Vertical", false);
        }
    }

    void adjustThumbCellSize(const int deltaPx) {
        if (!thumbnailMode || deltaPx == 0) return;
        const int next = std::clamp(thumbLayout.cellSize + deltaPx, 96, 384);
        if (next == thumbLayout.cellSize) return;
        thumbLayout.cellSize = next;
        saveSettings();
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        needsRender = true;
        showToast("Thumbnails: " + std::to_string(thumbLayout.cellSize) + "px");
    }

    void toggleFavoritesFilter() {
        if (!thumbnailMode || showingEmptyMessage) return;
        favorites.reloadIfChanged();
        if (!thumbFavoritesOnly) {
            const auto favs = favoritesInCurrentFolder();
            if (favs.empty()) {
                showToast("No favorites in this folder");
                return;
            }
            thumbFavoritesOnly = true;
            const std::filesystem::path focusPath = activeContextFilePath();
            syncThumbFilesFromFolderIndex(
                    focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
            thumbScrollY = 0.0;
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            needsRender = true;
            showToast("Favorites Only (" + std::to_string(thumbFiles.size()) + ")");
        } else {
            thumbFavoritesOnly = false;
            const std::filesystem::path focusPath = activeContextPath();
            syncThumbFilesFromFolderIndex(
                    focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            needsRender = true;
            showToast("Showing All Files");
        }
    }

    void renameCurrentFile() {
        if (transferInProgress || showingEmptyMessage) return;
        const std::filesystem::path target = activeContextFilePath();
        if (target.empty()) return;

        const std::string oldName = utf8FromPath(target.filename());
        windowHost.setContextMenuOpen(true);
        resetCursorIdle(true);
        const std::optional<std::string> newNameOpt = platform::promptTextDialog(
                activeWindow(), "Rename Image", "Enter new filename:", oldName, /*selectStemOnly=*/true);
        windowHost.setContextMenuOpen(false);
        resetCursorIdle(true);
        if (!newNameOpt.has_value()) return;

        std::string newName = *newNameOpt;
        while (!newName.empty() && (newName.front() == ' ' || newName.front() == '\t')) newName.erase(newName.begin());
        while (!newName.empty() && (newName.back() == ' ' || newName.back() == '\t')) newName.pop_back();
        if (newName.empty() || newName == oldName) return;
        if (newName.find('/') != std::string::npos || newName.find('\\') != std::string::npos ||
            newName.find(':') != std::string::npos || newName.find('*') != std::string::npos ||
            newName.find('?') != std::string::npos || newName.find('"') != std::string::npos ||
            newName.find('<') != std::string::npos || newName.find('>') != std::string::npos ||
            newName.find('|') != std::string::npos) {
            platform::showMessageDialog(activeWindow(), "Rename", "Filename contains invalid characters.", true);
            return;
        }

        const std::filesystem::path newPath = target.parent_path() / pathFromUtf8(newName);
        std::error_code ec;
        if (std::filesystem::exists(newPath, ec) && !ec && !pathsEqual(target, newPath)) {
            platform::showMessageDialog(activeWindow(), "Rename", "A file with that name already exists.", true);
            return;
        }

        ec.clear();
        std::filesystem::rename(target, newPath, ec);
        if (ec) {
            platform::showMessageDialog(activeWindow(), "Rename", "Could not rename file: " + ec.message(), true);
            return;
        }

        const std::filesystem::path resolvedNew = resolveFullPath(newPath);
        favorites.rename(target, resolvedNew);
        folderIndex.renameFile(target, resolvedNew);
        folderWatcher.clearPending();
        if (!thumbnailMode && pathsEqual(currentFilePath, target)) {
            currentFilePath = resolvedNew;
            updateWindowTitle(currentFilePath);
            prefetcher.requestNeighbors();
        } else if (thumbnailMode) {
            syncThumbFilesFromFolderIndex(resolvedNew, thumbSelected);
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            needsRender = true;
        }
        showToast("Renamed: " + newName);
        log("Renamed " + oldName + " -> " + newName);
    }

    void toggleHudPinned() {
        hudPinned = !hudPinned;
        saveSettings();
        needsRender = true;
        if (!hudPinned) {
            showToast("Status Overlay: OFF", 900);
        }
    }

    bool isSelectedThumbRendering() const {
        return thumbnailMode &&
               thumbSelected < thumbFiles.size() &&
               thumbFileToSlot.find(thumbSelected) == thumbFileToSlot.end() &&
               thumbFailedIndices.find(thumbSelected) == thumbFailedIndices.end();
    }

    std::string buildPinnedHudText() {
        if (thumbnailMode) {
            std::string label;
            if (!thumbFiles.empty()) {
                label = std::to_string(thumbSelected + 1) + " / " + std::to_string(thumbFiles.size());
                if (thumbSelected < thumbFiles.size()) {
                    label += "  |  " + utf8FromPath(thumbFiles[thumbSelected].filename());
                }
            } else {
                label = "Empty";
            }
            if (thumbFavoritesOnly) label += "  [Favorites]";
            if (isSelectedThumbRendering()) label += "  [Rendering...]";
            label += "  (" + std::to_string(thumbLayout.cellSize) + "px)";
            return label;
        }
        if (showingEmptyMessage || !hasLoadedImage) return "No image";
        std::string label;
        if (folderIndex.isReady()) {
            const size_t total = folderIndex.imageCount();
            if (total > 0) {
                label = std::to_string(folderIndex.currentIndex() + 1) + " / " + std::to_string(total) + "  |  ";
            }
        } else {
            label = "Indexing...  |  ";
        }
        label += utf8FromPath(currentFilePath.filename());
        label += "  (" + std::to_string(effectiveImageWidth()) + "x" + std::to_string(effectiveImageHeight()) + ")";
        if (std::abs(zoomLevel - 1.0) > 0.01) {
            label += "  " + std::to_string(static_cast<int>(std::lround(zoomLevel * 100.0))) + "%";
        }
        if (viewRotationQuad != 0) {
            label += "  " + std::to_string(viewRotationQuad * 90) + "\xC2\xB0";
        }
        if (activeAnimation.has_value() && activeAnimation->isAnimated()) {
            label += animPaused ? "  [Paused]" : "  [Anim]";
        }
        if (slideshowActive) label += "  [Slideshow]";
        return label;
    }

    bool hasActiveToast() const {
        return !toastText.empty() && std::chrono::steady_clock::now() < toastExpiresAt;
    }

    void updateHudOverlay(const int vpW, const int vpH) {
        if (hudMaterialInstance == nullptr || engine == nullptr || scene == nullptr || vpW <= 0 || vpH <= 0) {
            return;
        }
        const auto now = std::chrono::steady_clock::now();
        std::string text;
        float opacity = 0.0f;

        if (!toastText.empty() && now < toastExpiresAt) {
            text = toastText;
            const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(toastExpiresAt - now).count();
            opacity = (remMs < 300) ? std::clamp(static_cast<float>(remMs) / 300.0f, 0.0f, 1.0f) : 1.0f;
            if (remMs <= 320) needsRender = true;
        } else {
            if (!toastText.empty()) {
                toastText.clear();
            }
            if (hudPinned) {
                text = buildPinnedHudText();
                opacity = 1.0f;
            } else if (isSelectedThumbRendering()) {
                text = "Rendering thumbnail...";
                opacity = 0.92f;
            }
        }

        if (text.empty() || opacity <= 0.005f) {
            if (hudInScene) {
                scene->remove(hudEntity);
                hudInScene = false;
            }
            lastRenderedHudText.clear();
            lastHudOpacity = -1.0f;
            return;
        }

        if (text != lastRenderedHudText || vpW != lastHudVpW || vpH != lastHudVpH) {
            const int pillH = 34;
            const int estW = static_cast<int>(text.size()) * 9 + 36;
            const int maxPillW = std::max(80, vpW - 24);
            const int pillW = std::clamp(estW, 120, std::min(760, maxPillW));

            std::vector<uint8_t> rgba(static_cast<size_t>(pillW) * static_cast<size_t>(pillH) * 4u, 0);
            const float radius = 10.0f;
            for (int y = 0; y < pillH; y++) {
                for (int x = 0; x < pillW; x++) {
                    const float px = static_cast<float>(x) + 0.5f;
                    const float py = static_cast<float>(y) + 0.5f;
                    const float rx = std::max(0.0f, std::abs(px - static_cast<float>(pillW) * 0.5f) - (static_cast<float>(pillW) * 0.5f - radius));
                    const float ry = std::max(0.0f, std::abs(py - static_cast<float>(pillH) * 0.5f) - (static_cast<float>(pillH) * 0.5f - radius));
                    const float dist = std::sqrt(rx * rx + ry * ry) - radius;
                    if (dist >= 0.75f) continue;
                    const float cov = std::clamp(0.75f - dist, 0.0f, 1.0f);
                    const bool isBorder = (dist > -1.35f);
                    const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(pillW) + static_cast<size_t>(x)) * 4u;
                    rgba[o + 0] = isBorder ? 86 : 16;
                    rgba[o + 1] = isBorder ? 92 : 18;
                    rgba[o + 2] = isBorder ? 104 : 22;
                    rgba[o + 3] = static_cast<uint8_t>(std::lround((isBorder ? 235.0f : 212.0f) * cov));
                }
            }
            platform::drawCenteredTextOnRgba(
                    rgba.data(), pillW, pillH,
                    12, 0, pillW - 12, pillH,
                    text, 15, false, 240, 244, 248, false);

            filament::Texture* oldTex = hudTexture;
            hudTexture = filament::Texture::Builder()
                    .width(static_cast<uint32_t>(pillW))
                    .height(static_cast<uint32_t>(pillH))
                    .levels(1)
                    .sampler(filament::Texture::Sampler::SAMPLER_2D)
                    .format(filament::Texture::InternalFormat::RGBA8)
                    .build(*engine);
            auto* kept = new std::vector<uint8_t>(std::move(rgba));
            filament::Texture::PixelBufferDescriptor buf(
                    kept->data(), kept->size(),
                    filament::Texture::Format::RGBA,
                    filament::Texture::Type::UBYTE,
                    [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
                    kept);
            hudTexture->setImage(*engine, 0, std::move(buf));

            filament::TextureSampler sampler(
                    filament::TextureSampler::MinFilter::LINEAR,
                    filament::TextureSampler::MagFilter::LINEAR,
                    filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
            hudMaterialInstance->setParameter("overlay", hudTexture, sampler);

            const float marginBottom = 16.0f;
            const float x0 = (static_cast<float>(vpW) - static_cast<float>(pillW)) * 0.5f;
            const float x1 = x0 + static_cast<float>(pillW);
            const float y1 = static_cast<float>(vpH) - marginBottom;
            const float y0 = std::max(4.0f, y1 - static_cast<float>(pillH));

            const float ndcX0 = (x0 / static_cast<float>(vpW)) * 2.0f - 1.0f;
            const float ndcX1 = (x1 / static_cast<float>(vpW)) * 2.0f - 1.0f;
            const float ndcY0 = 1.0f - (y0 / static_cast<float>(vpH)) * 2.0f;
            const float ndcY1 = 1.0f - (y1 / static_cast<float>(vpH)) * 2.0f;

            std::vector<QuadVertex> verts = {
                    {ndcX0, ndcY0, 0.0f, 0.0f, 0.0f},
                    {ndcX1, ndcY0, 0.0f, 1.0f, 0.0f},
                    {ndcX1, ndcY1, 0.0f, 1.0f, 1.0f},
                    {ndcX0, ndcY1, 0.0f, 0.0f, 1.0f},
                    {0.0f,  0.0f,  0.0f, 0.0f, 0.0f},
            };
            std::vector<uint16_t> idxs = {0, 1, 2, 0, 2, 3};

            if (hudVertexBuffer == nullptr) {
                hudVertexBuffer = filament::VertexBuffer::Builder()
                        .vertexCount(5)
                        .bufferCount(1)
                        .attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
                                offsetof(QuadVertex, x), sizeof(QuadVertex))
                        .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
                                offsetof(QuadVertex, u), sizeof(QuadVertex))
                        .build(*engine);
            }
            if (hudIndexBuffer == nullptr) {
                hudIndexBuffer = filament::IndexBuffer::Builder()
                        .indexCount(6)
                        .bufferType(filament::IndexBuffer::IndexType::USHORT)
                        .build(*engine);
                hudIndexBuffer->setBuffer(*engine, handedOver(std::move(idxs)));
            }
            hudVertexBuffer->setBufferAt(*engine, 0, handedOver(std::move(verts)));

            if (!hudBuilt) {
                filament::Box bounds;
                bounds.set({-1.0f, -1.0f, -0.01f}, {1.0f, 1.0f, 0.01f});
                filament::RenderableManager::Builder(1)
                        .boundingBox(bounds)
                        .material(0, hudMaterialInstance)
                        .geometry(0, filament::RenderableManager::PrimitiveType::TRIANGLES,
                                hudVertexBuffer, hudIndexBuffer, 0, 6)
                        .priority(7)
                        .culling(false)
                        .receiveShadows(false)
                        .castShadows(false)
                        .build(*engine, hudEntity);
                hudBuilt = true;
            }
            if (!hudInScene) {
                scene->addEntity(hudEntity);
                hudInScene = true;
            }
            if (oldTex != nullptr) {
                engine->flushAndWait();
                engine->destroy(oldTex);
            }
            lastRenderedHudText = text;
            lastHudVpW = vpW;
            lastHudVpH = vpH;
        }

        if (std::abs(opacity - lastHudOpacity) > 0.005f) {
            hudMaterialInstance->setParameter("opacity", opacity);
            lastHudOpacity = opacity;
        }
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
            const int contentW = (hasLoadedImage && effectiveImageWidth() > 0) ? effectiveImageWidth() : DEFAULT_WINDOW_WIDTH;
            const int contentH = (hasLoadedImage && effectiveImageHeight() > 0) ? effectiveImageHeight() : DEFAULT_WINDOW_HEIGHT;
            const WindowRect rect = windowRectForImage(contentW, contentH, monitor, viewSizeMode);
            swapToStandby(rect, std::nullopt);
        }
        saveSettings();
        showToast(std::string("Black Background: ") + (blackBackground ? "ON" : "OFF"));
        log(std::string("Black background: ") + (blackBackground ? "ON" : "OFF"));
    }

    void buildMetadataTitleAndText(std::string& outTitle, std::string& outText) const {
        const std::filesystem::path targetPath = activeContextFilePath();
        const int knownW = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageWidth : 0;
        const int knownH = (!thumbnailMode && hasLoadedImage && pathsEqual(targetPath, currentFilePath)) ? imageHeight : 0;
        outText = formatImageMetadataReport(targetPath, knownW, knownH);
        outTitle = "Image Info";
        if (!targetPath.empty()) {
            const std::string fname = utf8FromPath(resolveFullPath(targetPath).filename());
            if (!fname.empty()) outTitle = fname + " - Metadata";
        }
    }

    void refreshMetadataWindow() {
        if (!windowHost.isMetadataWindowOpen()) return;
        std::string title, text;
        buildMetadataTitleAndText(title, text);
        windowHost.updateMetadataWindow(title, text);
    }

    void openMetadataWindow() {
        std::string title, text;
        buildMetadataTitleAndText(title, text);
        const MonitorBounds mon = monitorForWindow(activeWindow());
        windowHost.openMetadataWindow(toPlatformRect(mon), title, text);
    }

    void closeMetadataWindow() {
        windowHost.closeMetadataWindow(activeSlot);
    }

    void toggleMetadataWindow() {
        if (windowHost.isMetadataWindowOpen()) {
            closeMetadataWindow();
            log("Metadata window: closed");
        } else {
            openMetadataWindow();
            log("Metadata window: opened");
        }
    }

    PixelRect fittedImageRectInMonitor() const {
        const int monW = std::max(1, fullscreenMonitor.width);
        const int monH = std::max(1, fullscreenMonitor.height);
        const int effW = effectiveImageWidth();
        const int effH = effectiveImageHeight();
        if (!hasLoadedImage || effW <= 0 || effH <= 0) {
            return {0, 0, monW, monH};
        }
        int fitW = effW;
        int fitH = effH;
        if (viewSizeMode == ViewSizeMode::Fullscreen) {
            const double scale = std::min(
                    static_cast<double>(monW) / static_cast<double>(effW),
                    static_cast<double>(monH) / static_cast<double>(effH));
            fitW = std::clamp(static_cast<int>(std::lround(effW * scale)), 1, monW);
            fitH = std::clamp(static_cast<int>(std::lround(effH * scale)), 1, monH);
        } else if (viewSizeMode == ViewSizeMode::Fit80) {
            const double scale = std::min(
                    (static_cast<double>(monW) * MAX_FIT_SCREEN_FRACTION) / static_cast<double>(effW),
                    (static_cast<double>(monH) * MAX_FIT_SCREEN_FRACTION) / static_cast<double>(effH));
            fitW = std::clamp(static_cast<int>(std::lround(effW * scale)), 1, monW);
            fitH = std::clamp(static_cast<int>(std::lround(effH * scale)), 1, monH);
        } else {
            if (effW > monW || effH > monH) {
                const double scale = std::min(
                        static_cast<double>(monW) / static_cast<double>(effW),
                        static_cast<double>(monH) / static_cast<double>(effH));
                fitW = std::clamp(static_cast<int>(std::lround(effW * scale)), 1, monW);
                fitH = std::clamp(static_cast<int>(std::lround(effH * scale)), 1, monH);
            } else {
                fitW = std::clamp(effW, 1, monW);
                fitH = std::clamp(effH, 1, monH);
            }
        }
        const int left = (monW - fitW) / 2;
        const int top = (monH - fitH) / 2;
        return {left, top, left + fitW, top + fitH};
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

    static std::vector<uint8_t> renderThumbPlaceholderRgba(
            const int dim, const std::string& label,
            const uint8_t bgR, const uint8_t bgG, const uint8_t bgB,
            const uint8_t borderR, const uint8_t borderG, const uint8_t borderB,
            const uint8_t textR, const uint8_t textG, const uint8_t textB) {
        std::vector<uint8_t> rgba(static_cast<size_t>(dim) * static_cast<size_t>(dim) * 4u, 255);
        for (int y = 0; y < dim; y++) {
            for (int x = 0; x < dim; x++) {
                const bool border = (x < 2 || y < 2 || x >= dim - 2 || y >= dim - 2);
                const size_t o = (static_cast<size_t>(y) * static_cast<size_t>(dim) + static_cast<size_t>(x)) * 4u;
                rgba[o + 0] = border ? borderR : bgR;
                rgba[o + 1] = border ? borderG : bgG;
                rgba[o + 2] = border ? borderB : bgB;
                rgba[o + 3] = 255;
            }
        }
        platform::drawCenteredTextOnRgba(
                rgba.data(), dim, dim,
                16, 16, dim - 16, dim - 16,
                label, 20, false, textR, textG, textB, true);
        return rgba;
    }

    void uploadThumbPlaceholderLayer(const uint32_t layer, std::vector<uint8_t> rgba) {
        auto* kept = new std::vector<uint8_t>(std::move(rgba));
        filament::Texture::PixelBufferDescriptor buffer(
                kept->data(),
                kept->size(),
                filament::Texture::Format::RGBA,
                filament::Texture::Type::UBYTE,
                [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
                kept);
        thumbArrayTexture->setImage(*engine, 0,
                0, 0, layer,
                static_cast<uint32_t>(ThumbCache::MAX_THUMB_DIM),
                static_cast<uint32_t>(ThumbCache::MAX_THUMB_DIM),
                1,
                std::move(buffer));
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

        uploadThumbPlaceholderLayer(
                THUMB_LOADING_LAYER,
                renderThumbPlaceholderRgba(
                        ThumbCache::MAX_THUMB_DIM, "Rendering...",
                        28, 31, 37, 46, 51, 61, 168, 178, 194));
        uploadThumbPlaceholderLayer(
                THUMB_FAILED_LAYER,
                renderThumbPlaceholderRgba(
                        ThumbCache::MAX_THUMB_DIM, "Unavailable",
                        44, 24, 26, 72, 38, 42, 204, 150, 154));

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
        // Always prioritize the currently selected thumbnail first if it hasn't finished rendering yet.
        bool selectedQueuedFirst = false;
        if (thumbSelected < thumbFiles.size()) {
            if (const auto it = thumbFileToSlot.find(thumbSelected); it != thumbFileToSlot.end()) {
                thumbGpuSlots[it->second].lastUsedTick = visibleTick;
            } else if (thumbFailedIndices.find(thumbSelected) == thumbFailedIndices.end()) {
                missingVisible.push_back(thumbSelected);
                selectedQueuedFirst = true;
            }
        }
        for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
            inspectRow(row, visibleTick, missingVisible);
        }
        if (selectedQueuedFirst && missingVisible.size() > 1) {
            // Remove duplicate of thumbSelected if it also appeared in the visible row scan.
            missingVisible.erase(
                    std::remove(missingVisible.begin() + 1, missingVisible.end(), thumbSelected),
                    missingVisible.end());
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
                for (uint32_t i = 0; i < THUMB_DYNAMIC_SLOTS; i++) {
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
                    if (thumbLayout.thumbInset > 0) {
                        const float cardR = failed ? 0.22f : 0.13f;
                        const float cardG = failed ? 0.11f : 0.14f;
                        const float cardB = failed ? 0.11f : 0.16f;
                        appendQuad(
                                cellX, cellY, cellX + thumbLayout.cellSize, cellY + thumbLayout.cellSize,
                                cardR, cardG, cardB,
                                0.0f, 0.0f, 0.0f, 0.0f,
                                0.0f, 0.0f);
                    }
                    if (!loaded) {
                        const float phLayer = static_cast<float>(failed ? THUMB_FAILED_LAYER : THUMB_LOADING_LAYER);
                        const float drawX = cellX + static_cast<float>(thumbLayout.thumbInset);
                        const float drawY = cellY + static_cast<float>(thumbLayout.thumbInset);
                        const float drawS = static_cast<float>(innerBox);
                        const float u0 = 0.5f * invAtlas;
                        const float v0 = 0.5f * invAtlas;
                        const float u1 = (static_cast<float>(ThumbCache::MAX_THUMB_DIM) - 0.5f) * invAtlas;
                        const float v1 = u1;
                        appendQuad(
                                drawX, drawY, drawX + drawS, drawY + drawS,
                                1.0f, 1.0f, 1.0f,
                                u0, v0, u1, v1,
                                phLayer, 1.0f);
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
                int vl = 0, vt = 0, vw = fbWidth, vh = fbHeight;
                activeImageViewportSize(fbWidth, fbHeight, vl, vt, vw, vh);
                vpW = static_cast<float>(std::max(1, vw));
                vpH = static_cast<float>(std::max(1, vh));
                imgW = vpW;
                imgH = vpH;
                imgRight = vpW;
                imgTop = 0.0f;
            } else if (effectiveImageWidth() > 0 && effectiveImageHeight() > 0) {
                const double windowAspect = static_cast<double>(fbWidth) / static_cast<double>(fbHeight);
                const double imageAspect = static_cast<double>(effectiveImageWidth()) / static_cast<double>(effectiveImageHeight());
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
            windowHost.getClientSize(slot.index, fbWidth, fbHeight);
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
            int vpLeft = 0, vpTop = 0, vpW = fbWidth, vpH = fbHeight;
            activeImageViewportSize(fbWidth, fbHeight, vpLeft, vpTop, vpW, vpH);
            const int vpBottom = std::max(0, fbHeight - (vpTop + vpH));
            slot.view->setViewport({vpLeft, vpBottom,
                    static_cast<uint32_t>(vpW), static_cast<uint32_t>(vpH)});
            applyImageQuadTransform(vpW, vpH);
            rebuildStarOverlayMesh(fbWidth, fbHeight);
            return;
        }

        slot.view->setViewport({0, 0, static_cast<uint32_t>(fbWidth), static_cast<uint32_t>(fbHeight)});
        applyImageQuadTransform(fbWidth, fbHeight);
        rebuildStarOverlayMesh(fbWidth, fbHeight);
    }

    bool renderSlot(WindowSlot& slot, const bool waitForPresent = false, const bool revealIfFirst = false) {
        if (slot.window == nullptr || engine == nullptr || slot.renderer == nullptr || slot.swapChain == nullptr) {
            return false;
        }
        if (glfwGetWindowAttrib(slot.window, GLFW_ICONIFIED) == GLFW_TRUE) return false;

        int fbWidth = 0;
        int fbHeight = 0;
        windowHost.getClientSize(slot.index, fbWidth, fbHeight);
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

        int hudVpW = fbWidth;
        int hudVpH = fbHeight;
        if (!thumbnailMode && useMonitorBackdropWindow()) {
            int vl = 0, vt = 0;
            activeImageViewportSize(fbWidth, fbHeight, vl, vt, hudVpW, hudVpH);
        }
        updateHudOverlay(hudVpW, hudVpH);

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
            windowHost.revealFirstWindow(slot.index);
            shown = true;
        }
        return flushed;
    }

    // Prepares and renders the new geometry/image into the hidden standby window while the active window
    // remains completely untouched, then swaps visibility on VBlank for a zero-stretch transition.
    bool swapToStandby(const WindowRect& targetRect, const std::optional<PixelRect>& targetClip) {
        WindowSlot& front = active();
        WindowSlot& back = standby();

        windowHost.moveAndResizeSlot(back.index, targetRect, /*isHidden=*/true, suppressResizeRender);
        if (targetClip.has_value()) {
            windowHost.applyClipRegion(back.index, *targetClip, false);
        } else {
            windowHost.clearClipRegion(back.index, false);
        }
        updateSlotLayout(back, targetRect.width, targetRect.height);
        const bool flushed = renderSlot(back, /*waitForPresent=*/true, /*revealIfFirst=*/false);

        windowHost.swapVisibleSlots(front.index, back.index);
        activeSlot = 1 - activeSlot;
        return flushed;
    }

    void uploadDecodedImage(LoadedImage& decoded, const std::string& label, const bool resizeWindow) {
        const bool isAnim = decoded.animation.has_value() && decoded.animation->isAnimated();
        const uint32_t levels = isAnim ? 1u : mipLevelsFor(decoded.width, decoded.height);
        filament::Texture* newTexture = filament::Texture::Builder()
                .width(static_cast<uint32_t>(decoded.width))
                .height(static_cast<uint32_t>(decoded.height))
                .levels(levels)
                .sampler(filament::Texture::Sampler::SAMPLER_2D)
                .format(filament::Texture::InternalFormat::SRGB8_A8)
                .usage(isAnim
                        ? filament::Texture::Usage::DEFAULT
                        : (filament::Texture::Usage::DEFAULT | filament::Texture::Usage::GEN_MIPMAPPABLE))
                .build(*engine);

        const size_t byteSize = static_cast<size_t>(decoded.width) * static_cast<size_t>(decoded.height) * 4u;
        auto* pixelOwner = new LoadedImage();
        pixelOwner->pixels = decoded.pixels;
        pixelOwner->allocator = decoded.allocator;
        decoded.pixels = nullptr;  // Ownership transferred to Filament.
        filament::Texture::PixelBufferDescriptor buffer(
                pixelOwner->pixels,
                byteSize,
                filament::Texture::Format::RGBA,
                filament::Texture::Type::UBYTE,
                [](void*, size_t, void* user) {
                    delete static_cast<LoadedImage*>(user);
                },
                pixelOwner);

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
        resetImageTransform();
        activeAnimation = std::move(decoded.animation);
        animFrameIndex = 0;
        animPaused = false;
        if (activeAnimation.has_value() && activeAnimation->isAnimated()) {
            const int delayMs = std::clamp(activeAnimation->frames[0].delayMs, 16, 10000);
            nextAnimFrameTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
        }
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
                    ? (windowHost.clipRegion(activeSlot) == *targetClip)
                    : !windowHost.hasClipRegion(activeSlot);
            if (clipMatches && windowHost.matchesWindowRect(activeSlot, monRect)) {
                updateSlotLayout(active(), monRect.width, monRect.height);
                windowHost.waitVBlank();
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
            if (windowHost.matchesWindowRect(activeSlot, targetRect) && !windowHost.hasClipRegion(activeSlot)) {
                updateSlotLayout(active(), targetRect.width, targetRect.height);
                windowHost.waitVBlank();
                flushed = renderSlot(active(), true, false);
            } else {
                flushed = swapToStandby(targetRect, std::nullopt);
            }
        } else {
            updateSlotLayout(active());
            windowHost.waitVBlank();
            flushed = renderSlot(active(), true, false);
        }

        if (previousTexture != nullptr) {
            if (!flushed) {
                engine->flushAndWait();
            }
            engine->destroy(previousTexture);
        }

        std::string loadMsg = "Loaded image: " + label + " (" + std::to_string(imageWidth) + "x" + std::to_string(imageHeight);
        if (activeAnimation.has_value() && activeAnimation->isAnimated()) {
            loadMsg += ", animated " + std::to_string(activeAnimation->frames.size()) + " frames";
        }
        loadMsg += ")";
        log(loadMsg);
    }

    bool loadImage(const std::filesystem::path& filePath, const bool resizeWindow, const bool updateFolderIndex) {
        if (thumbnailMode) {
            thumbCache.clearPending();
        }
        LoadedImage decoded;
        if (std::optional<LoadedImage> prefetched = prefetcher.take(filePath)) {
            decoded = std::move(*prefetched);
        } else {
            decoded = decodeImageFile(filePath, /*decodeAnimation=*/true);
        }
        if (decoded.pixels == nullptr) {
            logError("Failed to decode image: " + utf8FromPath(filePath) + " (" + decoded.error + ")");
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
        if (!folderIndex.isReady()) {
            showToast("Indexing folder...", 900);
            return;
        }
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
        if (thumbFavoritesOnly) {
            favorites.reloadIfChanged();
            std::vector<std::filesystem::path> filtered;
            filtered.reserve(imgs.size());
            for (auto& f : imgs) {
                if (favorites.contains(f)) {
                    filtered.push_back(std::move(f));
                }
            }
            if (filtered.empty()) {
                thumbFavoritesOnly = false;
                showToast("Favorites filter cleared");
            } else {
                dirs.clear();
                imgs = std::move(filtered);
            }
        }
        const size_t newDirCount = dirs.size();

        std::vector<std::filesystem::path> combined;
        combined.reserve(dirs.size() + imgs.size());
        for (auto& d : dirs) combined.push_back(std::move(d));
        for (auto& f : imgs) combined.push_back(std::move(f));

        if (combined != thumbFiles || newDirCount != thumbDirCount) {
            // Preserve already-uploaded GPU thumbnail layers across re-sorts/updates so
            // Thumbnail View stays instant with zero flicker or re-decode.
            std::unordered_map<std::string, uint32_t> pathToSlot;
            pathToSlot.reserve(thumbFileToSlot.size());
            for (const auto& [oldIdx, slotIdx] : thumbFileToSlot) {
                if (oldIdx < thumbFiles.size() && thumbGpuSlots[slotIdx].occupied) {
                    pathToSlot[utf8FromPath(thumbFiles[oldIdx])] = slotIdx;
                }
            }
            std::unordered_set<std::string> failedPaths;
            failedPaths.reserve(thumbFailedIndices.size());
            for (const size_t oldIdx : thumbFailedIndices) {
                if (oldIdx < thumbFiles.size()) {
                    failedPaths.insert(utf8FromPath(thumbFiles[oldIdx]));
                }
            }

            thumbFolderGen++;
            thumbFiles = std::move(combined);
            thumbDirCount = newDirCount;
            thumbFileToSlot.clear();
            thumbFailedIndices.clear();

            std::array<bool, THUMB_GPU_SLOTS> slotKept{};
            for (size_t newIdx = 0; newIdx < thumbFiles.size(); newIdx++) {
                const std::string key = utf8FromPath(thumbFiles[newIdx]);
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
            for (uint32_t i = 0; i < THUMB_DYNAMIC_SLOTS; i++) {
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
        saveSettings();
        showToast(std::string("Sort: ") + (order == FolderSortOrder::LastModified ? "Last Modified" : "Name"));
        log(std::string("Sort order: ") + (order == FolderSortOrder::LastModified ? "Last Modified" : "Name"));
    }

    void deleteCurrentImage() {
        if (transferInProgress || showingEmptyMessage) return;
        const std::filesystem::path target = activeContextFilePath();
        if (target.empty()) return;

        const size_t prevThumbIdx = thumbSelected;
        if (thumbnailMode && !isThumbDirectory(thumbSelected) && thumbSelected < thumbFiles.size()) {
            selectFolderIndexByPath(thumbFiles[thumbSelected]);
        }

        std::string err;
        if (!platform::recycleFileToTrash(activeWindow(), target, err)) {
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
        log("External folder change in " + utf8FromPath(watchedDir)
                + " (images=" + std::to_string(latest.size())
                + ", dirs=" + std::to_string(latestDirs.size()) + ")");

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
        if (thumbnailMode && thumbFavoritesOnly && !isNowFav) {
            syncThumbFilesFromFolderIndex(std::nullopt, thumbSelected);
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
        }
        starDirty = true;
        needsRender = true;
        showToast(isNowFav ? "Added to Favorites" : "Removed from Favorites", 1100);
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
        thumbCache.clearPending();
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
            if (windowHost.matchesWindowRect(activeSlot, targetRect) && !windowHost.hasClipRegion(activeSlot)) {
                updateSlotLayout(active(), targetRect.width, targetRect.height);
                windowHost.waitVBlank();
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
        std::string title = "epsydo - No images";
        if (!dir.empty() && !dir.filename().empty()) {
            title = utf8FromPath(dir.filename()) + " (empty)";
        }
        currentTitle = std::move(title);
        windowHost.setTitle(currentTitle);
        if (windowHost.isMetadataWindowOpen()) {
            refreshMetadataWindow();
        }
    }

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

        windowHost.setContextMenuOpen(true);
        resetCursorIdle(true);
        const std::optional<std::filesystem::path> destOpt =
                platform::pickFolderDialog(activeWindow(), "Move Favorites", "Move");
        windowHost.setContextMenuOpen(false);
        resetCursorIdle(true);
        if (!destOpt.has_value() || destOpt->empty()) return;

        const std::filesystem::path destDir = resolveFullPath(stripTrailingSeparators(*destOpt));
        const std::filesystem::path activeDir = activeFolderPath();
        const bool destIsCurrentDir = !activeDir.empty() && pathsEqual(activeDir, destDir);

        if (thumbnailMode && !isThumbDirectory(thumbSelected) && thumbSelected < thumbFiles.size()) {
            selectFolderIndexByPath(thumbFiles[thumbSelected]);
        }

        std::unordered_set<std::string> pendingKeys;
        pendingKeys.reserve(list.size());
        for (const std::filesystem::path& item : list) {
            pendingKeys.insert(FavoritesStore::normalizeKey(item));
        }

        struct CompletedMoveEvent {
            std::filesystem::path src;
            std::filesystem::path finalDest;
            platform::MoveFileOutcome outcome = platform::MoveFileOutcome::Failed;
            std::string error;
        };

        std::mutex eventMutex;
        std::vector<CompletedMoveEvent> completedEvents;
        std::string activeFilename;
        std::atomic<size_t> activeFileIndex{0};
        std::atomic<int> currentFileSubProgress{0};
        std::atomic<bool> workerDone{false};

        transferInProgress = true;
        moveCancelRequested.store(false, std::memory_order_relaxed);
        resetCursorIdle(true);
        const MonitorBounds mon = monitorForWindow(activeWindow());
        windowHost.openProgressDialog(toPlatformRect(mon), "Moving Favorites", list.size(), moveCancelRequested);

        std::thread worker([&]() {
            platform::MoveProgressCallbacks progressCtx{&moveCancelRequested, &currentFileSubProgress};
            for (size_t i = 0; i < list.size(); i++) {
                if (moveCancelRequested.load(std::memory_order_relaxed)) {
                    break;
                }
                const std::filesystem::path& src = list[i];
                activeFileIndex.store(i, std::memory_order_relaxed);
                currentFileSubProgress.store(0, std::memory_order_relaxed);
                {
                    const std::lock_guard<std::mutex> lock(eventMutex);
                    activeFilename = utf8FromPath(src.filename());
                }

                std::filesystem::path finalDest;
                std::string moveError;
                const platform::MoveFileOutcome outcome = platform::moveFilePreservingTimestamps(
                        src, destDir, finalDest, moveError, &progressCtx);
                {
                    const std::lock_guard<std::mutex> lock(eventMutex);
                    completedEvents.push_back({src, std::move(finalDest), outcome, std::move(moveError)});
                }
                if (outcome == platform::MoveFileOutcome::Cancelled) {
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
            windowHost.pumpDialogEvents(0);

            std::vector<CompletedMoveEvent> batch;
            std::string currentNameCopy;
            {
                const std::lock_guard<std::mutex> lock(eventMutex);
                batch.swap(completedEvents);
                currentNameCopy = activeFilename;
            }

            bool thumbNeedsUpdate = false;
            for (const CompletedMoveEvent& ev : batch) {
                pendingKeys.erase(FavoritesStore::normalizeKey(ev.src));
                if (ev.outcome == platform::MoveFileOutcome::Cancelled) {
                    cancelled = true;
                    continue;
                }
                processedCount++;
                if (ev.outcome == platform::MoveFileOutcome::Missing) {
                    favorites.remove(ev.src);
                    if (folderIndex.removeFile(ev.src) && thumbnailMode) {
                        thumbNeedsUpdate = true;
                    }
                    continue;
                }
                if (ev.outcome == platform::MoveFileOutcome::Failed) {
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
                            windowHost.bringProgressDialogToFront();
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

            const bool cancelingNow = moveCancelRequested.load(std::memory_order_relaxed);
            const size_t dispIdx = activeFileIndex.load(std::memory_order_relaxed);
            std::string statusText;
            if (!cancelingNow && dispIdx != lastDisplayedIndex && dispIdx < list.size()) {
                lastDisplayedIndex = dispIdx;
                statusText = "Moving " + std::to_string(dispIdx + 1) + " of "
                        + std::to_string(list.size()) + ": " + currentNameCopy;
            }
            const int sub = workerDone.load(std::memory_order_acquire)
                    ? 0
                    : std::clamp(currentFileSubProgress.load(std::memory_order_relaxed), 0, 1000);
            const int barPos = std::min(
                    static_cast<int>(list.size() * 1000u),
                    static_cast<int>(processedCount * 1000u) + sub);
            const int updateBar = (barPos != lastBarPos) ? (lastBarPos = barPos) : -1;
            if (!statusText.empty() || updateBar >= 0) {
                windowHost.updateProgressDialog(statusText, updateBar);
            }

            if (workerDone.load(std::memory_order_acquire)) {
                const std::lock_guard<std::mutex> lock(eventMutex);
                if (completedEvents.empty()) {
                    break;
                }
            }
            windowHost.pumpDialogEvents(15);
        }

        if (worker.joinable()) {
            worker.join();
        }
        if (moveCancelRequested.load(std::memory_order_relaxed)) {
            cancelled = true;
        }
        windowHost.closeProgressDialog();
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

        windowHost.focusSlot(activeSlot);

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

        stopSlideshow(false);
        thumbFavoritesOnly = false;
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
        log("Opened thumbnail directory: " + utf8FromPath(activeFolderPath())
                + " (items=" + std::to_string(thumbFiles.size())
                + ", dirs=" + std::to_string(thumbDirCount) + ")");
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
        if (!folderIndex.isReady()) {
            showToast("Indexing folder...", 900);
            return;
        }
        if (folderIndex.imageCount() == 0 && folderIndex.allDirectories().empty()) return;
        stopSlideshow(false);
        ensureThumbResourcesInitialized();

        const MonitorBounds monitor = (fullscreen || blackBackground)
                ? fullscreenMonitor
                : monitorForWindow(activeWindow());
        fullscreen = false;
        if (viewSizeMode == ViewSizeMode::Fullscreen) {
            viewSizeMode = ViewSizeMode::Fit80;
        }
        thumbnailMode = true;
        panningImage = false;
        applyBackgroundClearColors();

        const std::optional<std::filesystem::path> focus =
                currentFilePath.empty() ? std::nullopt : std::optional<std::filesystem::path>(currentFilePath);
        syncThumbFilesFromFolderIndex(focus, thumbDirCount + folderIndex.currentIndex());

        const WindowRect targetRect = centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout);
        thumbScrollY = 0.0;
        ensureSelectedThumbVisible(targetRect.width, targetRect.height);
        thumbQueueDirty = true;
        rebuildThumbGridMesh(targetRect.width, targetRect.height);
        setSceneMode(true);
        swapToStandby(targetRect, std::nullopt);
        log("Entered thumbnail mode: " + utf8FromPath(activeFolderPath())
                + " (items=" + std::to_string(thumbFiles.size())
                + ", dirs=" + std::to_string(thumbDirCount) + ")");
    }

    void exitThumbnailModeAndOpenSelected(const bool toggledByKey = false) {
        if (!thumbnailMode) return;
        if (thumbSelected < thumbFiles.size() && isThumbDirectory(thumbSelected)) {
            if (!toggledByKey || !hasLoadedImage) {
                navigateThumbnailDirectory(thumbFiles[thumbSelected]);
                return;
            }
            // Pressed T while hovering a folder tile -> return to previously open image cleanly.
            thumbCache.clearPending();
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
            const std::filesystem::path chosen = thumbFiles[thumbSelected];
            selectFolderIndexByPath(chosen);
            if (loadImage(chosen, true, false)) return;
        }
        // Fallback if no images exist in folder or selected failed to decode.
        if (!hasLoadedImage) return;
        thumbCache.clearPending();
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
        } else if (isSelectedThumbRendering()) {
            // Bump newly selected unrendered tile to the front of the worker queue immediately.
            thumbQueueDirty = true;
        }
        thumbGridDirty = true;
        needsRender = true;
    }

    void handleDisplayChanged() {
        if (activeWindow() == nullptr) return;
        const MonitorBounds monitor = monitorForWindow(activeWindow());
        log("Display configuration changed: active monitor " + std::to_string(monitor.width)
                + "x" + std::to_string(monitor.height)
                + " at (" + std::to_string(monitor.x) + "," + std::to_string(monitor.y) + ")");
        if (!thumbnailMode && (fullscreen || blackBackground)) {
            fullscreenMonitor = monitor;
            const WindowRect monRect{
                    monitor.x, monitor.y,
                    monitor.width, monitor.height + WINDOW_ROWS_BELOW_MONITOR};
            const std::optional<PixelRect> targetClip = blackBackground
                    ? std::nullopt
                    : std::optional<PixelRect>(fittedImageRectInMonitor());
            swapToStandby(monRect, targetClip);
        } else if (thumbnailMode) {
            const WindowRect targetRect = centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout);
            ensureSelectedThumbVisible(targetRect.width, targetRect.height);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            swapToStandby(targetRect, std::nullopt);
        } else {
            needsRender = true;
        }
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
        log("Dropped path: " + utf8FromPath(clean));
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
                    ? (windowHost.clipRegion(activeSlot) == *targetClip)
                    : !windowHost.hasClipRegion(activeSlot);
            if (clipMatches && windowHost.matchesWindowRect(activeSlot, monRect)) {
                updateSlotLayout(active(), monRect.width, monRect.height);
                windowHost.waitVBlank();
                renderSlot(active(), true, false);
            } else {
                swapToStandby(monRect, targetClip);
            }
        } else {
            const int contentW = (hasLoadedImage && effectiveImageWidth() > 0) ? effectiveImageWidth() : DEFAULT_WINDOW_WIDTH;
            const int contentH = (hasLoadedImage && effectiveImageHeight() > 0) ? effectiveImageHeight() : DEFAULT_WINDOW_HEIGHT;
            const WindowRect rect = windowRectForImage(contentW, contentH, monitor, targetMode);
            swapToStandby(rect, std::nullopt);
        }
        saveSettings();
        const char* modeName = targetMode == ViewSizeMode::Fullscreen ? "Fullscreen"
                : (targetMode == ViewSizeMode::Actual ? "Actual Size" : "Fit 80%");
        showToast(std::string("View: ") + modeName);
        log(std::string("View size mode: ") + modeName);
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

    void showContextMenu(const int screenX, const int screenY) {
        if (transferInProgress || activeWindow() == nullptr) return;

        // When right-clicking a thumbnail in Thumbnail View, select it so copy/open actions target it.
        if (thumbnailMode) {
            int clientX = 0;
            int clientY = 0;
            if (windowHost.screenToClient(activeSlot, screenX, screenY, clientX, clientY)) {
                const int hit = hitTestThumbnail(clientX, clientY);
                if (hit >= 0) {
                    selectThumbnailIndex(static_cast<size_t>(hit), false);
                    renderSlot(active());
                }
            }
        }

        favorites.reloadIfChanged();
        const std::filesystem::path itemPath = activeContextPath();
        const std::filesystem::path targetPath = activeContextFilePath();

        platform::ContextMenuState state;
        state.hasItem = !itemPath.empty();
        state.hasImage = !targetPath.empty();
        state.infoOpen = windowHost.isMetadataWindowOpen();
        state.isFavorite = state.hasImage && favorites.contains(targetPath);
        state.hasFolderFavorites = !favoritesInCurrentFolder().empty();
        state.favoritesFilterActive = thumbFavoritesOnly;
        state.hasThumbItems = !showingEmptyMessage &&
                (folderIndex.imageCount() > 0 || !folderIndex.allDirectories().empty());
        state.hasFolderImages = !showingEmptyMessage && folderIndex.imageCount() > 0;
        state.canCheckDuplicates = !showingEmptyMessage && folderIndex.imageCount() >= 2;
        state.thumbnailMode = thumbnailMode;
        state.hasParentFolder = hasParentFolder();
        state.blackBackgroundEnabled = !thumbnailMode && !showingEmptyMessage;
        state.blackBackgroundChecked = blackBackground;
        state.isZoomed = !thumbnailMode && !showingEmptyMessage && hasLoadedImage && std::abs(zoomLevel - 1.0) > 0.01;
        state.canTransform = !thumbnailMode && !showingEmptyMessage && hasLoadedImage;
        state.hudPinned = hudPinned;
        state.isAnimated = activeAnimation.has_value() && activeAnimation->isAnimated();
        state.animPaused = animPaused;
        state.slideshowActive = slideshowActive;
        state.slideshowIntervalMs = slideshowIntervalMs;
        state.slideshowShuffle = slideshowShuffle;
        state.activeSizeMode = (viewSizeMode == ViewSizeMode::Fullscreen)
                ? 1
                : (viewSizeMode == ViewSizeMode::Actual ? 2 : 0);
        state.activeSortMode = (folderIndex.sortOrder() == FolderSortOrder::LastModified) ? 0 : 1;

        const platform::MenuAction chosen = windowHost.showContextMenu(activeSlot, screenX, screenY, state);
        switch (chosen) {
            case platform::MenuAction::CopyFilename:
                if (state.hasItem) {
                    if (platform::copyTextToClipboard(activeWindow(), utf8FromPath(resolveFullPath(itemPath).filename()))) {
                        showToast("Copied filename");
                    }
                }
                break;
            case platform::MenuAction::CopyPath:
                if (state.hasItem) {
                    if (platform::copyTextToClipboard(activeWindow(), utf8FromPath(resolveFullPath(itemPath)))) {
                        showToast("Copied path");
                    }
                }
                break;
            case platform::MenuAction::CopyImage:
                if (state.hasImage) {
                    if (copyImageToClipboard(activeWindow(), targetPath)) {
                        showToast("Copied image");
                    }
                }
                break;
            case platform::MenuAction::OpenFolder:
                if (state.hasItem) {
                    platform::revealInFileManager(itemPath);
                }
                break;
            case platform::MenuAction::Rename:
                renameCurrentFile();
                break;
            case platform::MenuAction::ImageInfo:
                toggleMetadataWindow();
                break;
            case platform::MenuAction::Delete:
                deleteCurrentImage();
                break;
            case platform::MenuAction::CheckDuplicates:
                checkForDuplicates();
                break;
            case platform::MenuAction::ToggleFavorite:
                toggleFavorite();
                break;
            case platform::MenuAction::PrevFavorite:
                navigateFavorite(-1);
                break;
            case platform::MenuAction::NextFavorite:
                navigateFavorite(1);
                break;
            case platform::MenuAction::FavoritesFilter:
                toggleFavoritesFilter();
                break;
            case platform::MenuAction::MoveFavorites:
                moveFavorites();
                break;
            case platform::MenuAction::Thumbnails:
                if (thumbnailMode) {
                    exitThumbnailModeAndOpenSelected(true);
                } else {
                    enterThumbnailMode();
                }
                break;
            case platform::MenuAction::ParentFolder:
                navigateToParentFolder();
                break;
            case platform::MenuAction::SizeFit80:
                setViewSizeMode(ViewSizeMode::Fit80);
                break;
            case platform::MenuAction::SizeFullscreen:
                setViewSizeMode(ViewSizeMode::Fullscreen);
                break;
            case platform::MenuAction::SizeActual:
                setViewSizeMode(ViewSizeMode::Actual);
                break;
            case platform::MenuAction::ResetZoom:
                resetZoom();
                break;
            case platform::MenuAction::RotateCW:
                rotateImage(1);
                break;
            case platform::MenuAction::RotateCCW:
                rotateImage(-1);
                break;
            case platform::MenuAction::FlipHorizontal:
                flipImage(true);
                break;
            case platform::MenuAction::FlipVertical:
                flipImage(false);
                break;
            case platform::MenuAction::BlackBackground:
                toggleBlackBackground();
                break;
            case platform::MenuAction::ToggleHud:
                toggleHudPinned();
                break;
            case platform::MenuAction::AnimPlayPause:
                toggleAnimPause();
                break;
            case platform::MenuAction::SlideshowToggle:
                toggleSlideshow();
                break;
            case platform::MenuAction::SlideshowInterval2s:
                setSlideshowInterval(2000);
                break;
            case platform::MenuAction::SlideshowInterval4s:
                setSlideshowInterval(4000);
                break;
            case platform::MenuAction::SlideshowInterval6s:
                setSlideshowInterval(6000);
                break;
            case platform::MenuAction::SlideshowInterval10s:
                setSlideshowInterval(10000);
                break;
            case platform::MenuAction::SlideshowShuffle:
                toggleSlideshowShuffle();
                break;
            case platform::MenuAction::SortLastModified:
                applySortOrder(FolderSortOrder::LastModified);
                break;
            case platform::MenuAction::SortName:
                applySortOrder(FolderSortOrder::Name);
                break;
            case platform::MenuAction::Quit:
                closeRequested = true;
                break;
            case platform::MenuAction::None:
                break;
        }
    }

    void destroy() {
        log("Shutdown started");
        windowHost.closeProgressDialog();
        windowHost.closeMetadataWindow(-1);
        // Hide the viewer immediately so quitting feels instant and never triggers "Not Responding"
        // while background thumbnail/prefetch workers finish any in-flight decode.
        windowHost.hideAllSlots();
        // Signal all background workers to stop in parallel before joining any of them.
        folderWatcher.requestStop();
        folderIndex.requestStop();
        prefetcher.requestStop();
        thumbCache.requestStop();
        folderWatcher.stop();
        folderIndex.stop();
        prefetcher.stop();
        thumbCache.stop();
        if (engine != nullptr) {
            engine->flushAndWait();
            if (hudInScene) {
                scene->remove(hudEntity);
                hudInScene = false;
            }
            if (hudBuilt) {
                engine->destroy(hudEntity);
                utils::EntityManager::get().destroy(hudEntity);
                hudEntity = {};
                hudBuilt = false;
            } else if (hudEntity) {
                utils::EntityManager::get().destroy(hudEntity);
                hudEntity = {};
            }
            if (hudTexture != nullptr) {
                engine->destroy(hudTexture);
                hudTexture = nullptr;
            }
            if (hudVertexBuffer != nullptr) {
                engine->destroy(hudVertexBuffer);
                hudVertexBuffer = nullptr;
            }
            if (hudIndexBuffer != nullptr) {
                engine->destroy(hudIndexBuffer);
                hudIndexBuffer = nullptr;
            }
            if (hudMaterialInstance != nullptr) {
                engine->destroy(hudMaterialInstance);
                hudMaterialInstance = nullptr;
            }
            if (hudMaterial != nullptr) {
                engine->destroy(hudMaterial);
                hudMaterial = nullptr;
            }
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
                glfwDestroyWindow(slot.window);
                slot.window = nullptr;
            }
        }
        windowHost.detachAndDestroy();
        log("Shutdown complete");
    }
};

void ViewerApp::checkForDuplicates() {
    if (transferInProgress || showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = folderIndex.allFiles();
    log("Check for Duplicates started (images=" + std::to_string(files.size()) + ")");
    if (files.size() < 2) {
        windowHost.setContextMenuOpen(true);
        resetCursorIdle(true);
        platform::showMessageDialog(activeWindow(), "Check for Duplicates",
                "No duplicate images were found in this folder.", false);
        windowHost.setContextMenuOpen(false);
        resetCursorIdle(true);
        return;
    }

    struct FileMeta {
        std::filesystem::path path;
        uint64_t size = 0;
        uint64_t lastWriteTime = UINT64_MAX;
        uint64_t creationTime = UINT64_MAX;
    };

    // Stage 1: Group by exact file size so uniquely sized files never need to be read.
    std::unordered_map<uint64_t, std::vector<FileMeta>> bySize;
    bySize.reserve(files.size());
    for (const std::filesystem::path& p : files) {
        const platform::FileTimes ft = platform::queryFileTimes(p);
        if (!ft.valid) continue;
        bySize[ft.sizeBytes].push_back({p, ft.sizeBytes, ft.lastWriteTicks, ft.creationTicks});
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
        windowHost.setContextMenuOpen(true);
        resetCursorIdle(true);
        platform::showMessageDialog(activeWindow(), "Check for Duplicates",
                "No duplicate images were found in this folder.", false);
        windowHost.setContextMenuOpen(false);
        resetCursorIdle(true);
        return;
    }

    // Stage 2: Compute SHA-256 checksums across CPU cores for all size-matched candidates.
    struct DuplicateItem {
        std::filesystem::path path;
        std::filesystem::path keptPath;
        uint64_t size = 0;
    };

    std::mutex scanMutex;
    std::string scanFilename;
    std::atomic<size_t> nextCandidate{0};
    std::atomic<size_t> scanCompleted{0};
    std::atomic<size_t> activeWorkers{0};
    std::unordered_map<std::string, std::vector<FileMeta>> byHash;

    transferInProgress = true;
    moveCancelRequested.store(false, std::memory_order_relaxed);
    resetCursorIdle(true);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    windowHost.openProgressDialog(toPlatformRect(mon), "Checking for Duplicates", candidates.size(), moveCancelRequested);

    const unsigned int hw = std::thread::hardware_concurrency();
    const size_t threadCount = std::min<size_t>(
            candidates.size(),
            static_cast<size_t>(std::clamp(hw == 0 ? 4u : hw, 2u, 8u)));
    activeWorkers.store(threadCount, std::memory_order_release);

    std::vector<std::thread> scanWorkers;
    scanWorkers.reserve(threadCount);
    for (size_t t = 0; t < threadCount; t++) {
        scanWorkers.emplace_back([&]() {
            for (;;) {
                if (moveCancelRequested.load(std::memory_order_relaxed)) break;
                const size_t i = nextCandidate.fetch_add(1, std::memory_order_relaxed);
                if (i >= candidates.size()) break;
                {
                    const std::lock_guard<std::mutex> lock(scanMutex);
                    scanFilename = utf8FromPath(candidates[i].path.filename());
                }
                if (auto digest = platform::computeFileSha256(candidates[i].path, &moveCancelRequested, nullptr)) {
                    std::string key(reinterpret_cast<const char*>(digest->data()), digest->size());
                    const std::lock_guard<std::mutex> lock(scanMutex);
                    byHash[std::move(key)].push_back(candidates[i]);
                }
                scanCompleted.fetch_add(1, std::memory_order_relaxed);
            }
            activeWorkers.fetch_sub(1, std::memory_order_acq_rel);
        });
    }

    size_t lastScanDisp = static_cast<size_t>(-1);
    int lastScanBar = -1;
    while (activeWorkers.load(std::memory_order_acquire) > 0) {
        windowHost.pumpDialogEvents(0);
        const bool canceling = moveCancelRequested.load(std::memory_order_relaxed);
        const size_t doneCount = scanCompleted.load(std::memory_order_relaxed);
        const size_t shownIdx = std::min(doneCount + 1, candidates.size());
        std::string statusText;
        if (!canceling && doneCount != lastScanDisp) {
            lastScanDisp = doneCount;
            std::string name;
            {
                const std::lock_guard<std::mutex> lock(scanMutex);
                name = scanFilename;
            }
            statusText = "Checking " + std::to_string(shownIdx) + " of "
                    + std::to_string(candidates.size()) + (name.empty() ? "" : (": " + name));
        }
        const int barPos = static_cast<int>(std::min(doneCount, candidates.size()) * 1000u);
        const int updateBar = (barPos != lastScanBar) ? (lastScanBar = barPos) : -1;
        if (!statusText.empty() || updateBar >= 0) {
            windowHost.updateProgressDialog(statusText, updateBar);
        }
        windowHost.pumpDialogEvents(15);
    }

    for (std::thread& w : scanWorkers) {
        if (w.joinable()) w.join();
    }
    const bool scanCancelled = moveCancelRequested.load(std::memory_order_relaxed);
    windowHost.closeProgressDialog();
    transferInProgress = false;
    resetCursorIdle(true);

    if (scanCancelled) {
        windowHost.focusSlot(activeSlot);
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
            const std::string nameA = utf8FromPath(a.path.filename());
            const std::string nameB = utf8FromPath(b.path.filename());
            if (nameA.size() != nameB.size()) return nameA.size() < nameB.size();
            return platform::caseInsensitiveCompare(nameA, nameB) < 0;
        });
        const std::filesystem::path& kept = group[0].path;
        for (size_t i = 1; i < group.size(); i++) {
            duplicates.push_back({group[i].path, kept, group[i].size});
            totalDuplicateBytes += group[i].size;
        }
    }

    if (duplicates.empty()) {
        windowHost.setContextMenuOpen(true);
        resetCursorIdle(true);
        platform::showMessageDialog(activeWindow(), "Check for Duplicates",
                "No duplicate images were found in this folder.", false);
        windowHost.setContextMenuOpen(false);
        resetCursorIdle(true);
        return;
    }

    const std::string dupWord = (duplicates.size() == 1) ? "duplicate image" : "duplicate images";
    const std::string grpWord = (duplicateGroups == 1) ? "group" : "groups";
    const std::string prompt =
            "Found " + std::to_string(duplicates.size()) + " " + dupWord +
            " across " + std::to_string(duplicateGroups) + " " + grpWord +
            " (" + formatBytes(totalDuplicateBytes) + ").\n\n"
            "The oldest copy of each image will be kept.\n"
            "Send the " + std::to_string(duplicates.size()) + " " + dupWord + " to the Recycle Bin?";

    windowHost.setContextMenuOpen(true);
    resetCursorIdle(true);
    const bool confirmed = platform::showConfirmYesNoDialog(activeWindow(), "Check for Duplicates", prompt);
    windowHost.setContextMenuOpen(false);
    resetCursorIdle(true);
    if (!confirmed) {
        return;
    }

    // Stage 3: Send duplicates to Recycle Bin in a single batched OS operation on a background thread.
    if (thumbnailMode && !isThumbDirectory(thumbSelected) && thumbSelected < thumbFiles.size()) {
        selectFolderIndexByPath(thumbFiles[thumbSelected]);
    }

    struct RecycledEvent {
        std::filesystem::path path;
        std::filesystem::path keptPath;
        bool ok = false;
        std::string error;
    };

    std::vector<std::filesystem::path> dupPaths;
    dupPaths.reserve(duplicates.size());
    for (const DuplicateItem& item : duplicates) {
        dupPaths.push_back(item.path);
    }

    std::mutex delMutex;
    std::vector<RecycledEvent> delEvents;
    std::string delFilename;
    std::atomic<size_t> delStarted{0};
    std::atomic<bool> delDone{false};

    transferInProgress = true;
    moveCancelRequested.store(false, std::memory_order_relaxed);
    resetCursorIdle(true);
    windowHost.openProgressDialog(toPlatformRect(mon), "Deleting Duplicates", duplicates.size(), moveCancelRequested);

    std::thread delWorker([&]() {
        platform::BatchRecycleCallbacks cb;
        cb.cancelRequested = &moveCancelRequested;
        cb.onItemStarting = [&](const size_t, const std::filesystem::path& path) {
            {
                const std::lock_guard<std::mutex> lock(delMutex);
                delFilename = utf8FromPath(path.filename());
            }
            delStarted.fetch_add(1, std::memory_order_relaxed);
        };
        cb.onItemFinished = [&](const size_t idx, const std::filesystem::path& path,
                                const bool ok, const std::string& err) {
            const std::lock_guard<std::mutex> lock(delMutex);
            delEvents.push_back({path, duplicates[idx].keptPath, ok, err});
        };
        platform::recycleFilesToTrash(nullptr, dupPaths, cb);
        delDone.store(true, std::memory_order_release);
    });

    size_t delProcessed = 0;
    int deletedCount = 0;
    int failedCount = 0;
    size_t lastDelDisp = 0;
    int lastDelBar = -1;
    bool pendingThumbRender = false;
    auto lastThumbRenderTime = std::chrono::steady_clock::now();
    std::filesystem::path replacementForCurrent;

    for (;;) {
        windowHost.pumpDialogEvents(0);

        std::vector<RecycledEvent> batch;
        std::string nameCopy;
        {
            const std::lock_guard<std::mutex> lock(delMutex);
            batch.swap(delEvents);
            nameCopy = delFilename;
        }

        std::vector<std::filesystem::path> succeededPaths;
        succeededPaths.reserve(batch.size());
        for (const RecycledEvent& ev : batch) {
            delProcessed++;
            if (!ev.ok) {
                failedCount++;
                log(ev.error);
                continue;
            }
            deletedCount++;
            succeededPaths.push_back(ev.path);
            if (!thumbnailMode && !currentFilePath.empty() && pathsEqual(ev.path, currentFilePath)) {
                replacementForCurrent = ev.keptPath;
            }
        }

        if (!succeededPaths.empty()) {
            favorites.removeBatch(succeededPaths);
            if (folderIndex.removeFiles(succeededPaths) > 0 && thumbnailMode) {
                pendingThumbRender = true;
            }
        }

        if (pendingThumbRender && thumbnailMode) {
            const auto now = std::chrono::steady_clock::now();
            if (now - lastThumbRenderTime >= std::chrono::milliseconds(100)) {
                lastThumbRenderTime = now;
                pendingThumbRender = false;
                syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
                ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
                thumbQueueDirty = true;
                thumbGridDirty = true;
                starDirty = true;
                renderSlot(active());
            }
        }

        const bool canceling = moveCancelRequested.load(std::memory_order_relaxed);
        const size_t started = delStarted.load(std::memory_order_relaxed);
        std::string statusText;
        if (!canceling && started != lastDelDisp && started > 0) {
            lastDelDisp = started;
            const size_t dispNum = std::min(started, duplicates.size());
            statusText = "Deleting " + std::to_string(dispNum) + " of "
                    + std::to_string(duplicates.size()) + ": " + nameCopy;
        }
        const int barPos = static_cast<int>(delProcessed * 1000u);
        const int updateBar = (barPos != lastDelBar) ? (lastDelBar = barPos) : -1;
        if (!statusText.empty() || updateBar >= 0) {
            windowHost.updateProgressDialog(statusText, updateBar);
        }

        if (delDone.load(std::memory_order_acquire)) {
            const std::lock_guard<std::mutex> lock(delMutex);
            if (delEvents.empty()) break;
        }
        windowHost.pumpDialogEvents(15);
    }

    if (delWorker.joinable()) delWorker.join();
    const bool delCancelled = moveCancelRequested.load(std::memory_order_relaxed);
    windowHost.closeProgressDialog();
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

    windowHost.focusSlot(activeSlot);

    log("Check for Duplicates: recycled " + std::to_string(deletedCount) + " duplicate(s)"
            + (delCancelled ? " (canceled)" : "")
            + (failedCount > 0 ? (" (" + std::to_string(failedCount) + " failed)") : ""));
}

void onKey(GLFWwindow* window, const int key, int, const int action, const int mods) {
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;
    if (app->transferInProgress) return;
    const bool noMods = (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    const bool ctrlOnly = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    if (action == GLFW_PRESS) {
        if (key == GLFW_KEY_Q && noMods) {
            app->closeRequested = true;
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_C) {
            if ((mods & GLFW_MOD_SHIFT) != 0) {
                app->copyPathRequested = true;
            } else {
                app->copyImageRequested = true;
            }
            return;
        }
        if (key == GLFW_KEY_F2 && noMods) {
            app->renameRequested = true;
            return;
        }
        if (key == GLFW_KEY_T && noMods) {
            app->toggleThumbnailModeRequested = true;
            return;
        }
        if (key == GLFW_KEY_B && noMods) {
            app->toggleBlackBackgroundRequested = true;
            return;
        }
        if (key == GLFW_KEY_S && noMods) {
            app->cycleSortRequested = true;
            return;
        }
        if (key == GLFW_KEY_SPACE && noMods) {
            app->toggleFavoriteRequested = true;
            return;
        }
        if (key == GLFW_KEY_M && noMods) {
            app->moveFavoritesRequested = true;
            return;
        }
        if (key == GLFW_KEY_I && noMods) {
            app->toggleInfoRequested = true;
            return;
        }
        if (key == GLFW_KEY_D && noMods) {
            app->deleteRequested = true;
            return;
        }
        if (key == GLFW_KEY_F && noMods && app->thumbnailMode) {
            app->toggleFavoritesFilterRequested = true;
            return;
        }
        if (key == GLFW_KEY_TAB && noMods) {
            app->toggleHudRequested = true;
            return;
        }
        if (key == GLFW_KEY_P && noMods) {
            app->toggleSlideshowRequested = true;
            return;
        }
        if (key == GLFW_KEY_K && noMods && !app->thumbnailMode) {
            app->toggleAnimPauseRequested = true;
            return;
        }
        if (key == GLFW_KEY_R && noMods && !app->thumbnailMode) {
            app->pendingRotateDelta += ((mods & GLFW_MOD_SHIFT) != 0) ? -1 : 1;
            return;
        }
        if (key == GLFW_KEY_H && noMods && !app->thumbnailMode) {
            app->flipHRequested = true;
            return;
        }
        if (key == GLFW_KEY_V && noMods && !app->thumbnailMode) {
            app->flipVRequested = true;
            return;
        }
        if ((key == GLFW_KEY_0 || key == GLFW_KEY_KP_0) && (noMods || ctrlOnly) && !app->thumbnailMode) {
            app->resetZoomRequested = true;
            return;
        }
        if ((key == GLFW_KEY_BACKSPACE && noMods) ||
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
            if (app->slideshowActive) {
                app->stopSlideshow(true);
            } else if (app->thumbnailMode) {
                app->toggleThumbnailModeRequested = true;
            } else {
                app->closeRequested = true;
            }
            return;
        }
        if (app->thumbnailMode && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)) {
            app->openSelectedThumbRequested = true;
            return;
        }
    }
    if (action == GLFW_PRESS || action == GLFW_REPEAT) {
        if (noMods) {
            if (key == GLFW_KEY_RIGHT_BRACKET) {
                app->pendingFavStep += 1;
                return;
            }
            if (key == GLFW_KEY_LEFT_BRACKET) {
                app->pendingFavStep -= 1;
                return;
            }
            if (!app->thumbnailMode && key == GLFW_KEY_PERIOD) {
                app->pendingAnimFrameStep += 1;
                return;
            }
            if (!app->thumbnailMode && key == GLFW_KEY_COMMA) {
                app->pendingAnimFrameStep -= 1;
                return;
            }
        }
        if (key == GLFW_KEY_EQUAL || key == GLFW_KEY_KP_ADD) {
            if (app->thumbnailMode) {
                app->pendingThumbSizeDelta += 24;
            } else {
                app->pendingImageZoomFactor *= 1.2;
                app->pendingImageZoomCursorX = static_cast<double>(app->active().viewportWidth) * 0.5;
                app->pendingImageZoomCursorY = static_cast<double>(app->active().viewportHeight) * 0.5;
                app->hasPendingImageZoom = true;
            }
            return;
        }
        if (key == GLFW_KEY_MINUS || key == GLFW_KEY_KP_SUBTRACT) {
            if (app->thumbnailMode) {
                app->pendingThumbSizeDelta -= 24;
            } else {
                app->pendingImageZoomFactor /= 1.2;
                app->pendingImageZoomCursorX = static_cast<double>(app->active().viewportWidth) * 0.5;
                app->pendingImageZoomCursorY = static_cast<double>(app->active().viewportHeight) * 0.5;
                app->hasPendingImageZoom = true;
            }
            return;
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
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || app->transferInProgress || window != app->activeWindow()) return;

    if (!app->thumbnailMode) {
        if (button == GLFW_MOUSE_BUTTON_MIDDLE && action == GLFW_PRESS) {
            app->resetZoomRequested = true;
            return;
        }
        if (button == GLFW_MOUSE_BUTTON_LEFT) {
            if (action == GLFW_PRESS && app->isImageZoomed()) {
                glfwGetCursorPos(window, &app->panLastCursorX, &app->panLastCursorY);
                app->panningImage = true;
            } else if (action == GLFW_RELEASE) {
                app->panningImage = false;
            }
        }
        return;
    }

    if (button != GLFW_MOUSE_BUTTON_LEFT || action != GLFW_PRESS) return;

    double cx = 0.0;
    double cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    const int hit = app->hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
    if (hit < 0) return;

    const auto now = std::chrono::steady_clock::now();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - app->lastClickTime).count();
    const size_t hitIdx = static_cast<size_t>(hit);
    const bool isDoubleClick = (hitIdx == app->lastClickedThumb &&
            elapsedMs >= 0 && elapsedMs <= static_cast<long long>(app->windowHost.doubleClickTimeMs()));

    app->lastClickedThumb = hitIdx;
    app->lastClickTime = now;
    app->selectThumbnailIndex(hitIdx, false);
    if (isDoubleClick) {
        app->openSelectedThumbRequested = true;
    }
}

void onCursorPos(GLFWwindow* window, const double xpos, const double ypos) {
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || !app->panningImage || window != app->activeWindow()) return;
    if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS || !app->isImageZoomed()) {
        app->panningImage = false;
        return;
    }
    const double dx = xpos - app->panLastCursorX;
    const double dy = ypos - app->panLastCursorY;
    app->panLastCursorX = xpos;
    app->panLastCursorY = ypos;
    if (dx != 0.0 || dy != 0.0) {
        app->panPxX += dx;
        app->panPxY += dy;
        app->updateSlotLayout(app->active(), app->active().viewportWidth, app->active().viewportHeight);
        app->needsRender = true;
    }
}

void onScroll(GLFWwindow* window, double, const double yoffset) {
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || app->transferInProgress || window != app->activeWindow() || yoffset == 0.0) return;

    const bool ctrlHeld = glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
            glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS;

    if (app->thumbnailMode) {
        if (ctrlHeld) {
            app->pendingThumbSizeDelta += (yoffset > 0.0) ? 24 : -24;
        } else {
            const int step = std::max(1, app->thumbLayout.cellSize + app->thumbLayout.thumbGap);
            app->pendingThumbScrollDelta -= yoffset * static_cast<double>(step) * 0.5;
        }
        return;
    }

    if (!app->showingEmptyMessage && app->hasLoadedImage) {
        double cx = 0.0;
        double cy = 0.0;
        glfwGetCursorPos(window, &cx, &cy);
        const double stepFactor = std::pow(1.15, yoffset);
        app->pendingImageZoomFactor *= stepFactor;
        app->pendingImageZoomCursorX = cx;
        app->pendingImageZoomCursorY = cy;
        app->hasPendingImageZoom = true;
    }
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
    glfwSetErrorCallback(onGlfwError);
    if (!glfwInit()) throw std::runtime_error("GLFW could not be started");
    log("GLFW initialized");

    ViewerApp app;
    app.slots[0].index = 0;
    app.slots[1].index = 1;

    try {
        const AppSettings savedSettings = SettingsStore::load();
        app.thumbLayout.cellSize = std::clamp(savedSettings.thumbCellSize, 96, 384);
        app.folderIndex.setSortOrder(savedSettings.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified);
        app.viewSizeMode = (savedSettings.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
                : (savedSettings.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
        app.blackBackground = savedSettings.blackBackground;
        app.slideshowIntervalMs = savedSettings.slideshowIntervalMs;
        app.slideshowShuffle = savedSettings.slideshowShuffle;
        app.hudPinned = savedSettings.hudPinned;
        log("Settings loaded: view_mode=" + std::to_string(savedSettings.viewSizeMode)
                + ", sort=" + std::to_string(savedSettings.sortOrder)
                + ", thumb_size=" + std::to_string(app.thumbLayout.cellSize)
                + ", black_bg=" + std::to_string(app.blackBackground ? 1 : 0));

        const MonitorBounds primary = boundsOfMonitor(glfwGetPrimaryMonitor());
        const size_t initialThumbCount = target.folderDirs.size() + target.folderFiles.size();
        WindowRect initialRect;
        if (target.isDirectory) {
            initialRect = centeredThumbWindowRect(initialThumbCount, primary, app.thumbLayout);
        } else {
            app.fullscreen = (app.viewSizeMode == ViewSizeMode::Fullscreen);
            if (app.fullscreen || app.blackBackground) {
                app.fullscreenMonitor = primary;
                initialRect = {primary.x, primary.y, primary.width, primary.height + WINDOW_ROWS_BELOW_MONITOR};
            } else {
                initialRect = windowRectForImage(target.image.width, target.image.height, primary, app.viewSizeMode);
            }
        }
        log("Primary monitor: " + std::to_string(primary.width) + "x" + std::to_string(primary.height)
                + " at (" + std::to_string(primary.x) + "," + std::to_string(primary.y) + "), initial rect: "
                + std::to_string(initialRect.width) + "x" + std::to_string(initialRect.height));

        platform::WindowHostCallbacks hostCallbacks;
        hostCallbacks.isMonitorBackdropActive = [&app]() { return app.useMonitorBackdropWindow(); };
        hostCallbacks.isThumbnailMode = [&app]() { return app.thumbnailMode; };
        hostCallbacks.isImageZoomed = [&app]() { return app.isImageZoomed(); };
        hostCallbacks.isTransferInProgress = [&app]() { return app.transferInProgress; };
        hostCallbacks.hitTestThumbnail = [&app](const int x, const int y) { return app.hitTestThumbnail(x, y); };
        hostCallbacks.onCloseRequested = [&app]() { app.closeRequested = true; };
        hostCallbacks.onContextMenuRequested = [&app](const int sx, const int sy) {
            app.pendingContextMenu = true;
            app.pendingContextMenuX = sx;
            app.pendingContextMenuY = sy;
        };
        hostCallbacks.onParentFolderRequested = [&app]() { app.parentFolderRequested = true; };
        hostCallbacks.onNeedRender = [&app]() { app.needsRender = true; };
        hostCallbacks.onDisplayChanged = [&app]() { app.displayChangedRequested = true; };
        app.windowHost.initOwner(initialRect, std::move(hostCallbacks));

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
            glfwSetCursorPosCallback(slot.window, onCursorPos);
            glfwSetScrollCallback(slot.window, onScroll);
            glfwSetFramebufferSizeCallback(slot.window, onFramebufferSize);
            glfwSetWindowRefreshCallback(slot.window, onWindowRefresh);
            glfwSetDropCallback(slot.window, onDrop);

            app.windowHost.attachSlot(slot.index, slot.window);
        }

        app.engine = filament::Engine::Builder()
                .backend(filament::Engine::Backend::VULKAN)
                .build();
        if (app.engine == nullptr) {
            target.image.release();
            throw std::runtime_error("Filament Vulkan engine could not be started");
        }
        log("Filament Vulkan engine initialized");

        app.scene = app.engine->createScene();
        app.cameraEntity = utils::EntityManager::get().create();
        app.camera = app.engine->createCamera(app.cameraEntity);
        app.camera->setProjection(filament::Camera::Projection::ORTHO, -1.0, 1.0, -1.0, 1.0, -1.0, 1.0);

        filament::Renderer::ClearOptions clear;
        clear.clearColor = {CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f};
        clear.clear = true;

        for (WindowSlot& slot : app.slots) {
            slot.swapChain = app.engine->createSwapChain(app.windowHost.nativeSwapChainHandle(slot.window));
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

        app.hudMaterial = filament::Material::Builder()
                .package(HUD_MATERIAL, sizeof(HUD_MATERIAL))
                .build(*app.engine);
        app.hudMaterialInstance = app.hudMaterial->createInstance();
        app.hudMaterialInstance->setParameter("opacity", 1.0f);
        app.hudEntity = utils::EntityManager::get().create();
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
            if (app.fullscreen && !app.blackBackground) {
                app.windowHost.applyClipRegion(app.activeSlot, app.fittedImageRectInMonitor(), false);
            }
            app.updateWindowTitle(app.currentFilePath);
            app.folderIndex.setCurrentFile(app.currentFilePath);
            app.folderWatcher.watch(app.currentFilePath.parent_path());
            app.prefetcher.requestNeighbors();
            app.updateSlotLayout(app.active(), initialRect.width, initialRect.height);
            app.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/true);
        }

        app.resetCursorIdle(false);
        log("Main event loop started");

        while (!app.closeRequested &&
               !glfwWindowShouldClose(app.slots[0].window) &&
               !glfwWindowShouldClose(app.slots[1].window)) {
            if (std::exchange(app.pendingContextMenu, false)) {
                app.showContextMenu(app.pendingContextMenuX, app.pendingContextMenuY);
            }
            if (std::exchange(app.copyImageRequested, false)) {
                const std::filesystem::path imgPath = app.activeContextFilePath();
                const std::filesystem::path itemPath = app.activeContextPath();
                if (!imgPath.empty()) {
                    if (copyImageToClipboard(app.activeWindow(), imgPath)) {
                        app.showToast("Copied image");
                    }
                } else if (!itemPath.empty()) {
                    if (platform::copyTextToClipboard(app.activeWindow(), utf8FromPath(resolveFullPath(itemPath).filename()))) {
                        app.showToast("Copied filename");
                    }
                }
            }
            if (std::exchange(app.copyPathRequested, false)) {
                const std::filesystem::path itemPath = app.activeContextPath();
                if (!itemPath.empty()) {
                    if (platform::copyTextToClipboard(app.activeWindow(), utf8FromPath(resolveFullPath(itemPath)))) {
                        app.showToast("Copied path");
                    }
                }
            }
            if (std::exchange(app.renameRequested, false)) {
                app.renameCurrentFile();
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
            if (std::exchange(app.toggleFavoritesFilterRequested, false)) {
                app.toggleFavoritesFilter();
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
            if (std::exchange(app.toggleHudRequested, false)) {
                app.toggleHudPinned();
            }
            if (std::exchange(app.toggleSlideshowRequested, false)) {
                app.toggleSlideshow();
            }
            if (std::exchange(app.toggleAnimPauseRequested, false)) {
                app.toggleAnimPause();
            }
            if (const int animStep = std::exchange(app.pendingAnimFrameStep, 0); animStep != 0) {
                app.stepAnimationFrame(animStep);
            }
            if (std::exchange(app.resetZoomRequested, false)) {
                app.resetZoom();
            }
            if (const int rotDelta = std::exchange(app.pendingRotateDelta, 0); rotDelta != 0) {
                app.rotateImage(rotDelta);
            }
            if (std::exchange(app.flipHRequested, false)) {
                app.flipImage(true);
            }
            if (std::exchange(app.flipVRequested, false)) {
                app.flipImage(false);
            }
            if (std::exchange(app.hasPendingImageZoom, false)) {
                const double factor = std::exchange(app.pendingImageZoomFactor, 1.0);
                app.zoomImageAt(factor, app.pendingImageZoomCursorX, app.pendingImageZoomCursorY);
            }
            if (const int thumbDelta = std::exchange(app.pendingThumbSizeDelta, 0); thumbDelta != 0) {
                app.adjustThumbCellSize(thumbDelta);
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
            if (std::exchange(app.displayChangedRequested, false)) {
                app.handleDisplayChanged();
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
            } else {
                if (const int step = std::exchange(app.pendingStep, 0); step != 0) {
                    app.navigateFolder(step);
                    if (app.slideshowActive) {
                        app.nextSlideshowTime = std::chrono::steady_clock::now() +
                                std::chrono::milliseconds(app.slideshowIntervalMs);
                    }
                }
                app.advanceAnimationIfDue();
                app.advanceSlideshowIfDue();
            }
            app.updateCursorAutoHide();
            if (app.hasActiveToast()) {
                const auto now = std::chrono::steady_clock::now();
                const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(app.toastExpiresAt - now).count();
                if (remMs <= 340) app.needsRender = true;
            } else if (!app.toastText.empty()) {
                app.needsRender = true;
            }
            if (app.needsRender) {
                app.renderSlot(app.active());
            }
            double waitSeconds = (app.thumbnailMode && app.thumbCache.hasPendingWork()) ? 0.012 : 0.05;
            if (!app.thumbnailMode && !app.animPaused &&
                app.activeAnimation.has_value() && app.activeAnimation->isAnimated()) {
                const auto now = std::chrono::steady_clock::now();
                const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(app.nextAnimFrameTime - now).count();
                waitSeconds = std::min(waitSeconds, std::max(0.004, static_cast<double>(remMs) * 0.001));
            }
            if (app.hasActiveToast()) {
                waitSeconds = std::min(waitSeconds, 0.016);
            }
            glfwWaitEventsTimeout(waitSeconds);
        }
        log(std::string("Main event loop exited (closeRequested=")
                + (app.closeRequested ? "1" : "0")
                + ", slot0ShouldClose=" + (glfwWindowShouldClose(app.slots[0].window) ? "1" : "0")
                + ", slot1ShouldClose=" + (glfwWindowShouldClose(app.slots[1].window) ? "1" : "0") + ")");
    } catch (...) {
        app.destroy();
        glfwTerminate();
        throw;
    }

    app.destroy();
    glfwTerminate();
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

    platform::installCrashHandlers(epsydoStderrLogPath(), platform::epsydoLogDir(), reportFatalCrash);
    std::set_terminate(onTerminate);
    utils::Panic::setPanicHandler(onFilamentPanic, nullptr);

    log(std::string("=== epsydo started (build ") + __DATE__ + " " + __TIME__ + ") ===");

    if (options.imagePath.empty()) {
        logWarn("Startup aborted: no image or folder specified");
        flushCapturedStderrToLog();
        showUserMessage("No image or folder specified.\nUsage: epsydo <image-or-folder> | install | uninstall", true);
        return 1;
    }

    const std::filesystem::path cleanTarget = stripTrailingSeparators(options.imagePath);
    log("Startup target: " + utf8FromPath(cleanTarget));
    std::error_code fsEc;
    if (!std::filesystem::exists(cleanTarget, fsEc) || fsEc) {
        logError("Startup target does not exist: " + utf8FromPath(options.imagePath));
        flushCapturedStderrToLog();
        showUserMessage("Path does not exist: " + utf8FromPath(options.imagePath), true);
        return 1;
    }

    StartupTarget target;
    target.path = cleanTarget;
    if (std::filesystem::is_directory(cleanTarget, fsEc) && !fsEc) {
        target.isDirectory = true;
        const AppSettings initSettings = SettingsStore::load();
        FolderIndex probe;
        probe.setSortOrder(initSettings.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified);
        probe.setDirectory(cleanTarget);
        target.folderDirs = probe.allDirectories();
        target.folderFiles = probe.allFiles();
        log("Startup directory indexed: dirs=" + std::to_string(target.folderDirs.size())
                + ", images=" + std::to_string(target.folderFiles.size()));
        if (target.folderDirs.empty() && target.folderFiles.empty()) {
            logWarn("Startup directory has no supported images or folders: " + utf8FromPath(cleanTarget));
            flushCapturedStderrToLog();
            showUserMessage("No supported images or folders found in: " + utf8FromPath(cleanTarget), true);
            return 1;
        }
    } else {
        std::error_code sizeEc;
        if (std::filesystem::file_size(cleanTarget, sizeEc) == 0 && !sizeEc) {
            logError("Startup image file is empty: " + utf8FromPath(cleanTarget));
            flushCapturedStderrToLog();
            showUserMessage("Image file is empty: " + utf8FromPath(cleanTarget), true);
            return 1;
        }
        target.image = decodeImageFile(cleanTarget, /*decodeAnimation=*/true);
        if (target.image.pixels == nullptr) {
            logError("Startup image decode failed: " + utf8FromPath(cleanTarget) + " (" + target.image.error + ")");
            flushCapturedStderrToLog();
            showUserMessage(target.image.error, true);
            return 1;
        }
    }

    try {
        run(std::move(target));
    } catch (const std::exception& error) {
        reportFatalException(error.what(), "Unhandled std::exception in main");
        return 1;
    } catch (...) {
        reportFatalException("Unknown exception in main", "Unhandled exception in main");
        return 1;
    }

    flushCapturedStderrToLog();
    log("=== epsydo exited cleanly ===");
    return 0;
}
