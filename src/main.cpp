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

#include "explorer_theme.h"
#include "explorer_ui.h"
#include "favorites.h"
#include "folder_index.h"
#include "folder_watcher.h"
#include "image_io.h"
#include "install.h"
#include "media_decode.h"
#include "metadata.h"
#include "modal_dialog.h"
#include "platform.h"
#include "settings.h"
#include "thumb_cache.h"
#include "ui_font.h"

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

constexpr uint8_t UI_MATERIAL[] = {
#include "ui_material.inc"
};

constexpr uint32_t UI_ICON_SLOTS = 256;
constexpr int UI_ICON_TEX_DIM = 32;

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
constexpr uint32_t THUMB_GPU_SLOTS = 512;
constexpr uint32_t THUMB_DYNAMIC_SLOTS = THUMB_GPU_SLOTS - 3;
constexpr uint32_t THUMB_VIDEO_PREVIEW_LAYER = THUMB_GPU_SLOTS - 3;
constexpr uint32_t THUMB_LOADING_LAYER = THUMB_GPU_SLOTS - 2;
constexpr uint32_t THUMB_FAILED_LAYER = THUMB_GPU_SLOTS - 1;

inline filament::TextureSampler thumbArraySampler() {
    filament::TextureSampler sampler(
            filament::TextureSampler::MinFilter::LINEAR_MIPMAP_LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
    return sampler;
}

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
    std::optional<platform::Rect> windowRect;
    bool dragGrab = false;
    int dragGrabX = 60;
    int dragGrabY = 20;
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
    bool launchedIntoExplorer = false;
    std::filesystem::path path;
    std::optional<platform::Rect> windowRect;
    bool dragGrab = false;
    int dragGrabX = 60;
    int dragGrabY = 20;
    LoadedImage image;
    std::vector<std::filesystem::path> folderDirs;
    std::vector<std::filesystem::path> folderFiles;
    std::vector<std::filesystem::path> folderOtherFiles;
};

CommandLineOptions parseCommandLine(const int argc, char** argv) {
    CommandLineOptions options;
    const std::vector<std::string> args = platform::commandLineArgs(argc, argv);
    for (const std::string& arg : args) {
        if (arg == "install") {
            options.install = true;
        } else if (arg == "uninstall") {
            options.uninstall = true;
        } else if (arg.rfind("--rect=", 0) == 0) {
            int rx = 0, ry = 0, rw = 0, rh = 0;
            if (std::sscanf(arg.c_str() + 7, "%d,%d,%d,%d", &rx, &ry, &rw, &rh) == 4 &&
                rw >= MIN_WINDOW_SIZE && rh >= MIN_WINDOW_SIZE) {
                options.windowRect = platform::Rect{rx, ry, rw, rh};
            }
        } else if (arg.rfind("--drag-grab=", 0) == 0) {
            int gx = 60, gy = 20;
            if (std::sscanf(arg.c_str() + 12, "%d,%d", &gx, &gy) == 2) {
                options.dragGrab = true;
                options.dragGrabX = std::clamp(gx, 12, 240);
                options.dragGrabY = std::clamp(gy, 8, 48);
            }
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
        worker_ = std::thread([this]() {
            try {
                runLoop();
            } catch (const std::exception& e) {
                logError(std::string("ImagePrefetcher exception: ") + e.what());
            } catch (...) {
                logError("ImagePrefetcher unknown exception");
            }
        });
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
    std::string pathKey;
    int width = 0;
    int height = 0;
    bool bottomIsLight = false;
    bool isFullFrameThumb = false;
    uint64_t lastUsedTick = 0;
};

struct ThumbTileBox {
    float x = 0.0f;
    float y = 0.0f;   // Content-space top Y (>= 0)
    float w = 1.0f;
    float h = 1.0f;
    int row = 0;
};

struct ThumbRowSpan {
    size_t startIdx = 0;
    size_t endIdx = 0;
    float y0 = 0.0f;
    float y1 = 0.0f;
};

struct ThumbGridMetrics {
    int fbWidth = 1;
    int fbHeight = 1;
    int gridX = 0;
    int gridY = 0;
    int gridW = 1;
    int gridH = 1;
    int cols = 1;
    int rows = 0;
    int visibleRows = 1;
    int stepX = 1;
    int stepY = 1;
    int gridLeft = 0;
    double maxScrollY = 0.0;
    bool galleryMode = false;
    std::vector<ThumbTileBox> tiles;
    std::vector<ThumbRowSpan> rowSpans;

    ThumbTileBox tileAt(const size_t idx, const int cellSize, const int pad) const {
        if (galleryMode && idx < tiles.size()) {
            return tiles[idx];
        }
        const int row = static_cast<int>(idx / static_cast<size_t>(std::max(1, cols)));
        const int col = static_cast<int>(idx % static_cast<size_t>(std::max(1, cols)));
        return {
            static_cast<float>(gridLeft + col * stepX),
            static_cast<float>(pad + row * stepY),
            static_cast<float>(cellSize),
            static_cast<float>(cellSize),
            row
        };
    }

    int rowForIndex(const size_t idx) const {
        if (galleryMode && idx < tiles.size()) {
            return tiles[idx].row;
        }
        return static_cast<int>(idx / static_cast<size_t>(std::max(1, cols)));
    }

    void rowRange(const int row, const size_t totalFiles, size_t& outStart, size_t& outEnd) const {
        if (galleryMode) {
            if (row >= 0 && static_cast<size_t>(row) < rowSpans.size()) {
                outStart = rowSpans[static_cast<size_t>(row)].startIdx;
                outEnd = std::min(totalFiles, rowSpans[static_cast<size_t>(row)].endIdx);
                return;
            }
            outStart = 0;
            outEnd = 0;
            return;
        }
        outStart = static_cast<size_t>(std::max(0, row)) * static_cast<size_t>(std::max(1, cols));
        outEnd = std::min(totalFiles, outStart + static_cast<size_t>(std::max(1, cols)));
    }

    void visibleRowRange(const double scrollY, const int pad, int& outFirst, int& outLast) const {
        if (rows <= 0) {
            outFirst = 0;
            outLast = -1;
            return;
        }
        if (galleryMode && !rowSpans.empty()) {
            const float viewTop = static_cast<float>(scrollY);
            const float viewBot = static_cast<float>(scrollY) + static_cast<float>(gridH);
            auto itFirst = std::lower_bound(
                    rowSpans.begin(), rowSpans.end(), viewTop,
                    [](const ThumbRowSpan& s, const float y) { return s.y1 < y; });
            const int first = (itFirst == rowSpans.end())
                    ? std::max(0, rows - 1)
                    : static_cast<int>(std::distance(rowSpans.begin(), itFirst));
            int last = first;
            while (last + 1 < rows && rowSpans[static_cast<size_t>(last + 1)].y0 <= viewBot) {
                last++;
            }
            outFirst = std::clamp(first, 0, rows - 1);
            outLast = std::clamp(last, outFirst, rows - 1);
            return;
        }
        outFirst = std::clamp(static_cast<int>((scrollY - pad) / std::max(1, stepY)), 0, rows - 1);
        outLast = std::clamp(static_cast<int>((scrollY + gridH - pad) / std::max(1, stepY)), outFirst, rows - 1);
    }
};

struct ExplorerTab {
    std::filesystem::path directory;
    std::vector<std::filesystem::path> backHistory;
    std::vector<std::filesystem::path> forwardHistory;
    std::filesystem::path selectedPath;
    double scrollY = 0.0;
    bool favoritesOnly = false;
};

struct NavTreeItem {
    platform::NavNode node;
    int depth = 0;
    bool expanded = false;
    bool childrenLoaded = false;
    std::vector<NavTreeItem> children;
};

struct WindowSlot {
    int index = 0;
    GLFWwindow* window = nullptr;
    filament::SwapChain* swapChain = nullptr;
    filament::Renderer* renderer = nullptr;
    filament::View* view = nullptr;
    int viewportWidth = 0;
    int viewportHeight = 0;
    int swapChainWidth = 0;
    int swapChainHeight = 0;
};

struct ViewerApp;

struct PendingTearOff {
    ViewerApp* source = nullptr;
    size_t tabIndex = 0;
    ExplorerTab tab;
    WindowRect rect{};
    int grabX = 60;
    int grabY = 20;
    int thumbCellSize = 216;
    int navPaneWidthDip = 232;
    bool chromeVisible = true;
    bool captionsVisible = true;
    bool galleryMode = false;
    FolderSortOrder sortOrder = FolderSortOrder::LastModified;
};

struct PendingDock {
    ViewerApp* source = nullptr;
    ViewerApp* target = nullptr;
    int targetClientX = 0;
    int targetClientY = 0;
    bool continueDragging = false;
};

struct PendingOpenImage {
    ViewerApp* source = nullptr;
    std::filesystem::path imagePath;
    MonitorBounds monitor{};
    FolderSortOrder sortOrder = FolderSortOrder::LastModified;
    int thumbCellSize = 216;
    int navPaneWidthDip = 232;
    bool chromeVisible = true;
    bool captionsVisible = true;
    bool galleryMode = false;
};

struct SharedRuntime {
    filament::Engine* engine = nullptr;
    filament::Material* imageMaterial = nullptr;
    filament::Material* thumbMaterial = nullptr;
    filament::Material* starMaterial = nullptr;
    filament::Material* hudMaterial = nullptr;
    filament::Material* uiMaterial = nullptr;

    // Shared Cobbletext UI font atlas & Windows Shell icon array texture (created once per process!).
    UiFontAtlas uiFont;
    filament::Texture* uiFontTexture = nullptr;
    uint64_t uploadedFontGen = 0;
    float uiFontDpi = 0.0f;

    filament::Texture* uiIconArrayTexture = nullptr;
    std::unordered_map<std::string, int> navIconKeyToLayer;
    int nextUiIconLayer = 0;
    int defaultFolderIconLayer = -1;
    std::vector<NavTreeItem> templateNavRoots;
    bool navInitialized = false;
    std::unordered_map<std::string, float> aspectRatioCache;
    std::unordered_map<std::string, uint16_t> colorMaskCache;

    std::vector<std::unique_ptr<ViewerApp>> windows;
    std::unique_ptr<ViewerApp> spareWindow;
    std::optional<PendingTearOff> pendingTearOff;
    std::optional<PendingDock> pendingDock;
    std::optional<PendingOpenImage> pendingOpenImage;

    void initEngineAndMaterials() {
        engine = filament::Engine::Builder()
                .backend(filament::Engine::Backend::VULKAN)
                .build();
        if (engine == nullptr) {
            throw std::runtime_error("Filament Vulkan engine could not be started");
        }
        log("Filament Vulkan engine initialized");

        imageMaterial = filament::Material::Builder()
                .package(IMAGE_MATERIAL, sizeof(IMAGE_MATERIAL))
                .build(*engine);
        thumbMaterial = filament::Material::Builder()
                .package(THUMB_GRID_MATERIAL, sizeof(THUMB_GRID_MATERIAL))
                .build(*engine);
        starMaterial = filament::Material::Builder()
                .package(STAR_MATERIAL, sizeof(STAR_MATERIAL))
                .build(*engine);
        hudMaterial = filament::Material::Builder()
                .package(HUD_MATERIAL, sizeof(HUD_MATERIAL))
                .build(*engine);
        uiMaterial = filament::Material::Builder()
                .package(UI_MATERIAL, sizeof(UI_MATERIAL))
                .build(*engine);
    }

    int uploadUiIconRgba(const std::string& key, const platform::RgbaBitmap& bmp) {
        if (uiIconArrayTexture == nullptr || engine == nullptr) return -1;
        if (bmp.width <= 0 || bmp.height <= 0 || bmp.rgba.empty()) return -1;
        if (const auto it = navIconKeyToLayer.find(key); it != navIconKeyToLayer.end()) {
            return it->second;
        }
        if (nextUiIconLayer >= static_cast<int>(UI_ICON_SLOTS)) {
            return -1;
        }
        std::vector<uint8_t> sized;
        if (bmp.width == UI_ICON_TEX_DIM && bmp.height == UI_ICON_TEX_DIM) {
            sized = bmp.rgba;
        } else {
            sized = resizeRgbaSrgb(bmp.rgba.data(), bmp.width, bmp.height, UI_ICON_TEX_DIM, UI_ICON_TEX_DIM);
        }
        if (sized.size() != static_cast<size_t>(UI_ICON_TEX_DIM) * static_cast<size_t>(UI_ICON_TEX_DIM) * 4u) {
            return -1;
        }

        const int layer = nextUiIconLayer++;
        auto* kept = new std::vector<uint8_t>(std::move(sized));
        filament::Texture::PixelBufferDescriptor buf(
                kept->data(),
                kept->size(),
                filament::Texture::Format::RGBA,
                filament::Texture::Type::UBYTE,
                [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
                kept);
        uiIconArrayTexture->setImage(*engine, 0,
                0, 0, static_cast<uint32_t>(layer),
                static_cast<uint32_t>(UI_ICON_TEX_DIM),
                static_cast<uint32_t>(UI_ICON_TEX_DIM),
                1,
                std::move(buf));
        navIconKeyToLayer[key] = layer;
        return layer;
    }

    int getOrLoadNavIconLayer(const platform::NavNode& node) {
        const std::string key = !node.iconKey.empty() ? node.iconKey : ("node:" + std::to_string(node.id));
        if (const auto it = navIconKeyToLayer.find(key); it != navIconKeyToLayer.end()) {
            return it->second;
        }
        const platform::RgbaBitmap bmp = platform::extractNavNodeIconRgba(node, UI_ICON_TEX_DIM);
        return uploadUiIconRgba(key, bmp);
    }

    void ensureTemplateNavTreeLoaded() {
        if (navInitialized) return;
        navInitialized = true;
        templateNavRoots.clear();

        std::vector<platform::NavNode> roots = platform::loadRootNavNodes();
        templateNavRoots.reserve(roots.size());
        for (platform::NavNode& r : roots) {
            NavTreeItem item;
            item.node = std::move(r);
            item.depth = 0;
            getOrLoadNavIconLayer(item.node);
            if (defaultFolderIconLayer < 0 && !item.node.fsPath.empty()) {
                defaultFolderIconLayer = getOrLoadNavIconLayer(item.node);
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
                    getOrLoadNavIconLayer(child.node);
                    item.children.push_back(std::move(child));
                }
            }
            templateNavRoots.push_back(std::move(item));
        }
        log("Loaded Windows Shell Namespace tree: roots=" + std::to_string(templateNavRoots.size()));
    }

    void ensureUiSharedInitialized(const float dpi);
    void syncUiFontTextureForAllWindows(ViewerApp* initiator = nullptr);

    void destroy() {
        if (engine != nullptr) {
            engine->flushAndWait();
            if (uiFontTexture != nullptr) {
                engine->destroy(uiFontTexture);
                uiFontTexture = nullptr;
            }
            if (uiIconArrayTexture != nullptr) {
                engine->destroy(uiIconArrayTexture);
                uiIconArrayTexture = nullptr;
            }
            if (uiMaterial != nullptr) {
                engine->destroy(uiMaterial);
                uiMaterial = nullptr;
            }
            if (hudMaterial != nullptr) {
                engine->destroy(hudMaterial);
                hudMaterial = nullptr;
            }
            if (starMaterial != nullptr) {
                engine->destroy(starMaterial);
                starMaterial = nullptr;
            }
            if (thumbMaterial != nullptr) {
                engine->destroy(thumbMaterial);
                thumbMaterial = nullptr;
            }
            if (imageMaterial != nullptr) {
                engine->destroy(imageMaterial);
                imageMaterial = nullptr;
            }
            filament::Engine::destroy(&engine);
            engine = nullptr;
        }
    }
};

struct ViewerApp {
    SharedRuntime* shared = nullptr;
    ViewerApp* parentWindow = nullptr;  // Non-owning pointer to Explorer window that opened this Image View
    platform::WindowHost windowHost;
    std::string currentTitle = "epsydo";
    std::filesystem::path currentFilePath;
    WindowSlot slots[2];
    int activeSlot = 0;

    filament::Engine* engine = nullptr;  // Non-owning pointer to shared->engine
    filament::Scene* scene = nullptr;
    filament::Camera* camera = nullptr;
    utils::Entity cameraEntity;

    // Single-image rendering resources.
    filament::MaterialInstance* materialInstance = nullptr;
    filament::VertexBuffer* vertexBuffer = nullptr;
    filament::IndexBuffer* indexBuffer = nullptr;
    filament::Texture* imageTexture = nullptr;
    utils::Entity quadEntity;
    bool quadInScene = false;
    bool hasLoadedImage = false;
    bool showingEmptyMessage = false;

    // Thumbnail grid rendering resources (single draw call via SAMPLER_2D_ARRAY).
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
    filament::MaterialInstance* starMaterialInstance = nullptr;
    filament::VertexBuffer* starVertexBuffer = nullptr;
    filament::IndexBuffer* starIndexBuffer = nullptr;
    uint32_t starVertexCapacity = 0;
    uint32_t starIndexCapacity = 0;
    utils::Entity starEntity;
    bool starBuilt = false;
    bool starInScene = false;
    bool starDirty = true;

    // HUD pinned status overlay rendering resources.
    filament::MaterialInstance* hudMaterialInstance = nullptr;
    filament::Texture* hudTexture = nullptr;
    filament::VertexBuffer* hudVertexBuffer = nullptr;
    filament::IndexBuffer* hudIndexBuffer = nullptr;
    utils::Entity hudEntity;
    bool hudBuilt = false;
    bool hudInScene = false;
    bool hudPinned = false;
    std::string lastRenderedHudText;
    int lastHudPillW = 0;
    int lastHudVpW = 0;
    int lastHudVpH = 0;
    float lastHudOpacity = -1.0f;

    // Styled Vulkan toast notification state (5-tone, rise-in -> 2s hold -> fade-down, hover-to-pause, click-to-dismiss).
    static constexpr int64_t TOAST_FADE_IN_MS = 220;
    static constexpr int64_t TOAST_FADE_OUT_MS = 260;
    std::string toastTitle;
    std::string toastMessage;
    ModalTone toastTone = ModalTone::Info;
    bool toastActive = false;
    int64_t toastElapsedMs = 0;
    int64_t toastHoldMs = 2000;
    std::chrono::steady_clock::time_point toastLastTick{};
    ToastLayout toastLayout{};
    bool toastHovered = false;
    bool toastCloseHovered = false;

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

    // Explorer UI overlay rendering resources (single draw call via shared UI_MATERIAL + Cobbletext font atlas).
    ExplorerTheme explorerTheme;
    filament::MaterialInstance* uiMaterialInstance = nullptr;
    filament::VertexBuffer* uiVertexBuffer = nullptr;
    filament::IndexBuffer* uiIndexBuffer = nullptr;
    uint32_t uiVertexCapacity = 0;
    uint32_t uiIndexCapacity = 0;
    utils::Entity uiEntity;
    bool uiBuilt = false;
    bool uiInScene = false;
    bool uiDirty = true;

    // Explorer View state (tabs, Windows Shell Namespace tree, custom Win11 border & chrome).
    bool launchedIntoExplorer = false;
    bool explorerChromeVisible = true;
    bool thumbCaptionsVisible = true;
    bool thumbGalleryMode = false;
    ExplorerDropdownKind openDropdown = ExplorerDropdownKind::None;
    ExplorerFilterType thumbFilterType = ExplorerFilterType::All;
    ExplorerOrientationFilter thumbFilterOrient = ExplorerOrientationFilter::Any;
    int thumbFilterColor = 0;  // 0 = Any, 1..9 = swatch index
    std::string searchQuery;
    bool searchFocused = false;
    bool ignoreNextSearchSlash = false;
    size_t searchCaretPos = 0;
    std::chrono::steady_clock::time_point searchCaretEpoch{};
    bool lastSearchCaretVisible = true;
    bool similarReviewActive = false;
    std::vector<std::filesystem::path> similarGroupedPaths;
    std::vector<std::filesystem::path> similarLowerResPaths;
    size_t similarGroupCount = 0;
    uint64_t similarLowerResBytes = 0;
    std::vector<float> thumbAspectRatios;
    uint64_t thumbAspectGen = 0;
    mutable ThumbGridMetrics cachedGalleryMetrics;
    mutable bool cachedGalleryValid = false;
    mutable int cachedGalleryFbW = 0;
    mutable int cachedGalleryFbH = 0;
    mutable int cachedGalleryGridX = 0;
    mutable int cachedGalleryGridW = 0;
    mutable int cachedGalleryGridH = 0;
    mutable int cachedGalleryCellSize = 0;
    mutable bool cachedGalleryChrome = true;
    mutable uint64_t cachedGalleryFolderGen = 0;
    mutable uint64_t cachedGalleryAspectGen = 0;
    mutable size_t cachedGalleryFileCount = 0;
    mutable size_t cachedGalleryDirCount = 0;
    bool explorerMaximized = false;
    bool explorerFocused = true;
    WindowRect explorerSavedRect{};
    bool hasExplorerSavedRect = false;
    WindowRect explorerRestoreRect{};
    int navPaneWidthDip = 232;
    float navScrollY = 0.0f;
    bool navSplitterDragging = false;
    bool navScrollbarDragging = false;
    float navScrollbarDragOffsetY = 0.0f;
    bool gridScrollbarDragging = false;
    float gridScrollbarDragOffsetY = 0.0f;
    bool gridScrollbarHovered = false;
    ExplorerHitResult explorerPressedHit{};
    bool explorerPressedMiddle = false;
    bool tabDragging = false;
    size_t tabDragIndex = 0;
    float tabDragStartX = 0.0f;
    float tabDragStartY = 0.0f;
    float tabDragGrabOffsetX = 0.0f;
    float tabDragOffsetX = 0.0f;
    float tabDragDetachThresholdDip = 10.0f;
    bool tearOffDragActive = false;
    int tearOffDragGrabX = 60;
    int tearOffDragGrabY = 20;
    int tearOffLastWinX = INT32_MIN;
    int tearOffLastWinY = INT32_MIN;
    ViewerApp* tearOffSourceWindow = nullptr;
    bool tearOffLeftSourceTabBar = true;
    bool modalActive = false;
    ModalDialogState modalState;
    ModalDialogLayout modalLayout;
    std::function<std::string(const std::string&)> modalValidator;
    bool navInitialized = false;
    std::vector<ExplorerTab> explorerTabs;
    size_t activeTabIndex = 0;
    std::vector<NavTreeItem> navRoots;
    ExplorerRegions explorerRegions;
    ExplorerUiState explorerState;
    std::vector<ExplorerTileCaption> currentVisibleCaptions;

    // Resize-path caches so live window scaling does zero disk I/O or tree flattening.
    std::filesystem::path cachedBreadcrumbDir;
    std::filesystem::path cachedNavActiveDir;
    bool navRowsCacheDirty = true;
    std::filesystem::path cachedStatusPath;
    uint64_t cachedStatusFolderGen = 0;
    std::string cachedStatusSizeSuffix;
    std::vector<std::string> thumbFilenamesUtf8;
    uint64_t lastScheduledThumbGen = 0;
    int lastScheduledFirstRow = -1;
    int lastScheduledLastRow = -1;
    int lastScheduledCols = -1;
    size_t lastScheduledSelected = static_cast<size_t>(-1);
    int lastPresentedWidth = 0;
    int lastPresentedHeight = 0;
    bool resizePendingPresent = false;
    std::chrono::steady_clock::time_point lastResizePresentTime{};

    // Pending Explorer actions.
    bool toggleExplorerChromeRequested = false;
    bool toggleCaptionsRequested = false;
    bool toggleGalleryModeRequested = false;
    bool newTabRequested = false;
    bool closeTabRequested = false;
    int cycleTabDelta = 0;
    bool navBackRequested = false;
    bool navForwardRequested = false;
    bool refreshFolderRequested = false;
    bool pendingAsyncTabReload = false;
    std::optional<std::filesystem::path> pendingAsyncTabFocus;
    std::optional<double> pendingAsyncTabScrollY;
    bool themeChangedRequested = false;
    bool toggleMaximizeRequested = false;

    // Thumbnail mode state.
    ThumbLayout thumbLayout;
    bool thumbnailMode = false;
    bool thumbFavoritesOnly = false;
    bool toggleThumbnailModeRequested = false;
    bool openSelectedThumbRequested = false;
    bool pendingDoubleClickOpen = false;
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

    // Hover-to-play video (silent) and audio (synced waveOut + flowing FFT waveform) preview state.
    media::VideoPreviewStream videoPreviewStream;
    media::AudioPreviewStream audioPreviewStream;
    std::vector<uint8_t> videoPreviewFrameScratch;
    bool videoPreviewPending = false;
    bool videoPreviewActive = false;
    bool videoPreviewHasFrame = false;
    bool videoPreviewIsAudio = false;
    size_t videoPreviewFileIndex = SIZE_MAX;
    std::filesystem::path videoPreviewPath;
    std::chrono::steady_clock::time_point videoHoverStartTime{};
    int videoPreviewW = 0;
    int videoPreviewH = 0;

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
        windowHost.updateCursorAutoHide(activeSlot, !thumbnailMode && !modalActive && !toastHovered);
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

    void applyFolderSettings(const std::filesystem::path& dirPath) {
        const AppSettings s = SettingsStore::loadForFolder(dirPath);
        folderIndex.setSortOrder(s.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified);
        thumbLayout.cellSize = std::clamp(s.thumbCellSize, 96, 512);
        viewSizeMode = (s.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
                : (s.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
        blackBackground = s.blackBackground;
        slideshowIntervalMs = std::clamp(s.slideshowIntervalMs, 500, 60000);
        slideshowShuffle = s.slideshowShuffle;
        hudPinned = s.hudPinned;
        explorerChromeVisible = s.explorerChromeVisible;
        thumbCaptionsVisible = s.thumbCaptionsVisible;
        thumbGalleryMode = s.thumbGalleryMode;
        navPaneWidthDip = std::clamp(s.navPaneWidthDip, 140, 520);
        cachedGalleryValid = false;
        thumbGridDirty = true;
        starDirty = true;
        navRowsCacheDirty = true;
        uiDirty = true;
        needsRender = true;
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
        s.explorerChromeVisible = explorerChromeVisible;
        s.thumbCaptionsVisible = thumbCaptionsVisible;
        s.thumbGalleryMode = thumbGalleryMode;
        s.navPaneWidthDip = navPaneWidthDip;
        SettingsStore::saveForFolder(activeFolderPath(), s);
    }

    static platform::ToastSoundKind soundKindForTone(const ModalTone tone) {
        switch (tone) {
            case ModalTone::Positive: return platform::ToastSoundKind::Positive;
            case ModalTone::Warning: return platform::ToastSoundKind::Warning;
            case ModalTone::Danger: return platform::ToastSoundKind::Danger;
            case ModalTone::Custom: return platform::ToastSoundKind::Custom;
            case ModalTone::Info:
            default: return platform::ToastSoundKind::Info;
        }
    }

    void showToast(
            const std::string& title,
            const std::string& message = {},
            const ModalTone tone = ModalTone::Info,
            const int holdMs = 2000) {
        if (title.empty() && message.empty()) return;
        toastTitle = title;
        toastMessage = message;
        toastTone = tone;
        toastActive = true;
        toastElapsedMs = 0;
        toastHoldMs = std::max(500, holdMs);
        toastLastTick = std::chrono::steady_clock::now();
        toastHovered = false;
        toastCloseHovered = false;
        uiDirty = true;
        needsRender = true;
        platform::playToastSound(soundKindForTone(tone));
    }

    void dismissToast() {
        if (!toastActive && toastTitle.empty() && toastMessage.empty()) return;
        toastActive = false;
        toastTitle.clear();
        toastMessage.clear();
        toastElapsedMs = 0;
        toastLayout = {};
        toastHovered = false;
        toastCloseHovered = false;
        uiDirty = true;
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
        if (notify) showToast("Slideshow Stopped", "", ModalTone::Info);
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
            showToast("Slideshow Unavailable", "Need at least 2 images in this folder.", ModalTone::Warning);
            return;
        }
        slideshowActive = true;
        rebuildSlideshowOrder();
        nextSlideshowTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(slideshowIntervalMs);
        const int secs = std::max(1, slideshowIntervalMs / 1000);
        showToast("Slideshow Started",
                std::to_string(secs) + "s interval" + (slideshowShuffle ? " · Shuffle on" : ""),
                ModalTone::Positive);
        log("Slideshow: ON (" + std::to_string(secs) + "s" + (slideshowShuffle ? ", shuffle" : "") + ")");
    }

    void setSlideshowInterval(const int ms) {
        slideshowIntervalMs = std::clamp(ms, 500, 60000);
        if (slideshowActive) {
            nextSlideshowTime = std::chrono::steady_clock::now() + std::chrono::milliseconds(slideshowIntervalMs);
        }
        saveSettings();
        showToast("Slideshow Interval", std::to_string(slideshowIntervalMs / 1000) + " seconds per image", ModalTone::Info);
    }

    void toggleSlideshowShuffle() {
        slideshowShuffle = !slideshowShuffle;
        if (slideshowActive) {
            rebuildSlideshowOrder();
        }
        saveSettings();
        showToast("Slideshow Shuffle", slideshowShuffle ? "Shuffle enabled" : "Shuffle disabled", ModalTone::Info);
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
        showToast(animPaused ? "Animation Paused" : "Animation Playing", "", ModalTone::Info);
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
        if (fbW <= 0 || fbH <= 0 || factor <= 0.0 || std::abs(factor - 1.0) < 1e-4) return;

        // In floating borderless Image View (neither Fullscreen nor Black Background),
        // mouse-wheel scaling resizes the borderless window itself (aspect-locked, anchored under cursor)
        // between MIN_WINDOW_SIZE and the monitor work area. Once the window reaches max monitor size,
        // further scroll-up smoothly zooms into the image; scrolling back down unzooms to 1.0 first,
        // then shrinks the window cleanly with zero empty borders.
        if (!useMonitorBackdropWindow() && shown) {
            const int effW = effectiveImageWidth();
            const int effH = effectiveImageHeight();
            if (effW > 0 && effH > 0) {
                const WindowRect cur = currentWindowRect();
                const platform::Rect work = platform::monitorWorkAreaAtPoint(
                        cur.x + cur.width / 2, cur.y + cur.height / 2);
                const int monW = std::max(MIN_WINDOW_SIZE, work.width > 0 ? work.width : 1920);
                const int monH = std::max(MIN_WINDOW_SIZE, work.height > 0 ? work.height : 1080);

                const double maxScale = std::min(
                        static_cast<double>(monW) / static_cast<double>(effW),
                        static_cast<double>(monH) / static_cast<double>(effH));
                const int maxWinW = std::clamp(static_cast<int>(std::lround(effW * maxScale)), MIN_WINDOW_SIZE, monW);
                const int maxWinH = std::clamp(static_cast<int>(std::lround(effH * maxScale)), MIN_WINDOW_SIZE, monH);

                const double minScale = std::max(
                        static_cast<double>(MIN_WINDOW_SIZE) / static_cast<double>(effW),
                        static_cast<double>(MIN_WINDOW_SIZE) / static_cast<double>(effH));

                double remainingFactor = factor;

                // If currently zoomed inside the window (> 1.0), scrolling down unzooms to 1.0 first.
                if (zoomLevel > 1.001 && remainingFactor < 1.0) {
                    const double targetZoom = zoomLevel * remainingFactor;
                    if (targetZoom > 1.02) {
                        const double oldZoom = zoomLevel;
                        const double cursorRelX = clientX - static_cast<double>(fbW) * 0.5;
                        const double cursorRelY = clientY - static_cast<double>(fbH) * 0.5;
                        const double ratio = targetZoom / oldZoom;
                        panPxX = cursorRelX - (cursorRelX - panPxX) * ratio;
                        panPxY = cursorRelY - (cursorRelY - panPxY) * ratio;
                        zoomLevel = targetZoom;
                        updateSlotLayout(active(), fbW, fbH);
                        needsRender = true;
                        return;
                    }
                    remainingFactor = targetZoom;
                    zoomLevel = 1.0;
                    panPxX = 0.0;
                    panPxY = 0.0;
                    panningImage = false;
                    if (remainingFactor >= 0.98) {
                        updateSlotLayout(active(), fbW, fbH);
                        needsRender = true;
                        return;
                    }
                }

                const bool atMaxWin = (cur.width >= maxWinW - 1 && cur.height >= maxWinH - 1);
                if (zoomLevel <= 1.001 && (remainingFactor < 1.0 || !atMaxWin)) {
                    const double curScale = std::min(
                            static_cast<double>(std::max(1, cur.width)) / static_cast<double>(effW),
                            static_cast<double>(std::max(1, cur.height)) / static_cast<double>(effH));
                    const double newScale = std::clamp(curScale * remainingFactor, minScale, maxScale);
                    const int newW = std::clamp(static_cast<int>(std::lround(effW * newScale)), MIN_WINDOW_SIZE, maxWinW);
                    const int newH = std::clamp(static_cast<int>(std::lround(effH * newScale)), MIN_WINDOW_SIZE, maxWinH);

                    if (newW != cur.width || newH != cur.height) {
                        const double fracX = std::clamp(clientX / static_cast<double>(std::max(1, cur.width)), 0.0, 1.0);
                        const double fracY = std::clamp(clientY / static_cast<double>(std::max(1, cur.height)), 0.0, 1.0);
                        const double screenCursorX = static_cast<double>(cur.x) + clientX;
                        const double screenCursorY = static_cast<double>(cur.y) + clientY;
                        int newX = static_cast<int>(std::lround(screenCursorX - fracX * static_cast<double>(newW)));
                        int newY = static_cast<int>(std::lround(screenCursorY - fracY * static_cast<double>(newH)));
                        if (work.width > 0 && work.height > 0) {
                            newX = std::clamp(newX, work.x, std::max(work.x, work.x + work.width - newW));
                            newY = std::clamp(newY, work.y, std::max(work.y, work.y + work.height - newH));
                        }
                        zoomLevel = 1.0;
                        panPxX = 0.0;
                        panPxY = 0.0;
                        panningImage = false;
                        swapToStandby({newX, newY, newW, newH}, std::nullopt);
                        return;
                    }
                    if (remainingFactor < 1.0) {
                        return;
                    }
                }
            }
        }

        int vpLeft = 0, vpTop = 0, vpW = fbW, vpH = fbH;
        activeImageViewportSize(fbW, fbH, vpLeft, vpTop, vpW, vpH);

        const double minZoom = (useMonitorBackdropWindow() && blackBackground) ? 0.25 : 1.0;
        const double oldZoom = zoomLevel;
        double newZoom = std::clamp(oldZoom * factor, minZoom, 16.0);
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
    }

    void resetZoom() {
        if (thumbnailMode || showingEmptyMessage || !hasLoadedImage) return;
        zoomLevel = 1.0;
        panPxX = 0.0;
        panPxY = 0.0;
        panningImage = false;
        if (!useMonitorBackdropWindow() && shown && activeWindow() != nullptr) {
            const MonitorBounds monitor = monitorForWindow(activeWindow());
            const ViewSizeMode nonFsMode = (viewSizeMode == ViewSizeMode::Actual)
                    ? ViewSizeMode::Actual
                    : ViewSizeMode::Fit80;
            const WindowRect rect = windowRectForImage(effectiveImageWidth(), effectiveImageHeight(), monitor, nonFsMode);
            const WindowRect cur = currentWindowRect();
            if (cur.width != rect.width || cur.height != rect.height) {
                swapToStandby(rect, std::nullopt);
                return;
            }
        }
        updateSlotLayout(active(), active().viewportWidth, active().viewportHeight);
        needsRender = true;
    }

    void applyTransformChange(const std::string&, const bool dimsChanged) {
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
        const int next = std::clamp(thumbLayout.cellSize + deltaPx, 96, 512);
        if (next == thumbLayout.cellSize) return;

        const int fbW = active().viewportWidth;
        const int fbH = active().viewportHeight;
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;

        // Keep the tile under the cursor (or top visible tile) anchored in place while scaling
        // instead of scrolling/jumping back to thumbSelected.
        std::optional<size_t> anchorIdx;
        double anchorOffsetFromGridTop = 0.0;
        if (!thumbFiles.empty() && fbW > 0 && fbH > 0) {
            const ThumbGridMetrics oldM = computeThumbMetrics(fbW, fbH);
            if (activeWindow() != nullptr) {
                double cx = 0.0, cy = 0.0;
                glfwGetCursorPos(activeWindow(), &cx, &cy);
                const int hit = hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
                if (hit >= 0 && static_cast<size_t>(hit) < thumbFiles.size()) {
                    anchorIdx = static_cast<size_t>(hit);
                }
            }
            if (!anchorIdx.has_value()) {
                int firstRow = 0, lastRow = -1;
                oldM.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
                if (lastRow >= firstRow) {
                    size_t rowStart = 0, rowEnd = 0;
                    oldM.rowRange(firstRow, thumbFiles.size(), rowStart, rowEnd);
                    if (rowStart < thumbFiles.size()) {
                        anchorIdx = rowStart;
                    }
                }
            }
            if (anchorIdx.has_value()) {
                const ThumbTileBox oldBox = oldM.tileAt(*anchorIdx, thumbLayout.cellSize, pad);
                anchorOffsetFromGridTop = static_cast<double>(oldBox.y) - thumbScrollY;
            }
        }

        thumbLayout.cellSize = next;
        saveSettings();

        if (!thumbFiles.empty() && fbW > 0 && fbH > 0) {
            const ThumbGridMetrics newM = computeThumbMetrics(fbW, fbH);
            if (anchorIdx.has_value()) {
                const ThumbTileBox newBox = newM.tileAt(*anchorIdx, thumbLayout.cellSize, pad);
                thumbScrollY = std::clamp(
                        static_cast<double>(newBox.y) - anchorOffsetFromGridTop,
                        0.0, newM.maxScrollY);
            } else {
                thumbScrollY = std::clamp(thumbScrollY, 0.0, newM.maxScrollY);
            }
        }

        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        needsRender = true;
    }

    void toggleFavoritesFilter() {
        if (!thumbnailMode || showingEmptyMessage) return;
        favorites.reloadIfChanged();
        if (!thumbFavoritesOnly) {
            const auto favs = favoritesInCurrentFolder();
            if (favs.empty()) {
                showToast("No Favorites", "No favorited images in this folder.", ModalTone::Warning);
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
            showToast("Favorites Only",
                    "Showing " + std::to_string(thumbFiles.size()) +
                    (thumbFiles.size() == 1 ? " favorited image" : " favorited images"),
                    ModalTone::Custom);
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
        }
    }

    void renameCurrentFile() {
        if (transferInProgress || showingEmptyMessage) return;
        const std::filesystem::path target = activeContextPath();
        if (target.empty()) return;

        std::error_code dirEc;
        const bool isDir = std::filesystem::is_directory(target, dirEc) && !dirEc;
        const std::string oldName = utf8FromPath(target.filename());

        auto trimName = [](std::string s) {
            while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
            while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.pop_back();
            return s;
        };

        const std::optional<std::string> newNameOpt = showInputModal(
                ModalTone::Positive,
                isDir ? "Rename Folder" : "Rename File",
                isDir ? "Enter a new name for this folder:" : "Enter a new filename:",
                oldName,
                /*selectStemOnly=*/!isDir,
                "Rename",
                [&](const std::string& raw) -> std::string {
                    const std::string trimmed = trimName(raw);
                    if (trimmed.empty()) return "Name cannot be empty.";
                    if (trimmed.find('/') != std::string::npos || trimmed.find('\\') != std::string::npos ||
                        trimmed.find(':') != std::string::npos || trimmed.find('*') != std::string::npos ||
                        trimmed.find('?') != std::string::npos || trimmed.find('"') != std::string::npos ||
                        trimmed.find('<') != std::string::npos || trimmed.find('>') != std::string::npos ||
                        trimmed.find('|') != std::string::npos) {
                        return "Name contains invalid characters.";
                    }
                    const std::filesystem::path candidate = target.parent_path() / pathFromUtf8(trimmed);
                    std::error_code ec;
                    if (std::filesystem::exists(candidate, ec) && !ec && !pathsEqual(target, candidate)) {
                        return "An item with that name already exists.";
                    }
                    return {};
                });
        if (!newNameOpt.has_value()) return;

        const std::string newName = trimName(*newNameOpt);
        if (newName.empty() || newName == oldName) return;

        const std::filesystem::path newPath = target.parent_path() / pathFromUtf8(newName);
        std::error_code ec;
        std::filesystem::rename(target, newPath, ec);
        if (ec) {
            showConfirmModal(ModalTone::Danger, "Rename Failed",
                    "Could not rename \"" + oldName + "\": " + ec.message(), "OK", "");
            return;
        }

        const std::filesystem::path resolvedNew = resolveFullPath(newPath);
        if (!isDir) {
            favorites.rename(target, resolvedNew);
        }
        if (!isDir && FolderIndex::isSupportedImageExtension(target) && FolderIndex::isSupportedImageExtension(resolvedNew)) {
            folderIndex.renameFile(target, resolvedNew);
        } else {
            folderIndex.refresh(resolvedNew);
        }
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
            uiDirty = true;
            needsRender = true;
        }
        showToast("Renamed", newName, ModalTone::Positive);
        log("Renamed " + oldName + " -> " + newName);
    }

    void toggleHudPinned() {
        hudPinned = !hudPinned;
        saveSettings();
        needsRender = true;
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
        return toastActive && (!toastTitle.empty() || !toastMessage.empty());
    }

    bool isToastAnimating() const {
        if (!hasActiveToast() || modalActive) return false;
        if (toastElapsedMs < TOAST_FADE_IN_MS) return true;
        if (!toastHovered && toastElapsedMs >= TOAST_FADE_IN_MS + toastHoldMs) return true;
        return false;
    }

    void currentToastAnim(const float dpi, float& outOpacity, float& outYOffsetPx) const {
        outOpacity = 0.0f;
        outYOffsetPx = 0.0f;
        if (!hasActiveToast()) return;

        if (toastElapsedMs < TOAST_FADE_IN_MS) {
            const float t = std::clamp(
                    static_cast<float>(toastElapsedMs) / static_cast<float>(TOAST_FADE_IN_MS), 0.0f, 1.0f);
            const float inv = 1.0f - t;
            const float eased = 1.0f - inv * inv * inv;  // Cubic ease-out rise
            outOpacity = std::max(0.02f, eased);
            outYOffsetPx = (1.0f - eased) * 24.0f * dpi;
            return;
        }

        const int64_t fadeOutStart = TOAST_FADE_IN_MS + toastHoldMs;
        if (toastElapsedMs < fadeOutStart) {
            outOpacity = 1.0f;
            outYOffsetPx = 0.0f;
            return;
        }

        const float t = std::clamp(
                static_cast<float>(toastElapsedMs - fadeOutStart) / static_cast<float>(TOAST_FADE_OUT_MS),
                0.0f, 1.0f);
        const float easeIn = t * t;  // Smooth drop & fade back down
        outOpacity = std::clamp(1.0f - easeIn, 0.0f, 1.0f);
        outYOffsetPx = easeIn * 20.0f * dpi;
    }

    void tickToastTimer() {
        if (!hasActiveToast()) return;
        const auto now = std::chrono::steady_clock::now();
        const int64_t dtMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - toastLastTick).count();
        toastLastTick = now;
        if (modalActive || dtMs <= 0) return;

        const int64_t fadeOutStart = TOAST_FADE_IN_MS + toastHoldMs;
        const int64_t totalMs = fadeOutStart + TOAST_FADE_OUT_MS;
        const int64_t prevElapsed = toastElapsedMs;

        if (toastHovered) {
            // Allow fade-in to finish while hovered, and snap back to full opacity if hovered during fade-out.
            if (toastElapsedMs < TOAST_FADE_IN_MS) {
                toastElapsedMs = std::min(TOAST_FADE_IN_MS, toastElapsedMs + dtMs);
                uiDirty = true;
                needsRender = true;
            } else if (toastElapsedMs >= fadeOutStart) {
                toastElapsedMs = std::max<int64_t>(TOAST_FADE_IN_MS, fadeOutStart - 1);
                uiDirty = true;
                needsRender = true;
            }
            return;
        }

        toastElapsedMs += dtMs;
        if (toastElapsedMs >= totalMs) {
            dismissToast();
            return;
        }
        const bool wasAnimating = (prevElapsed < TOAST_FADE_IN_MS) || (prevElapsed >= fadeOutStart);
        const bool nowAnimating = (toastElapsedMs < TOAST_FADE_IN_MS) || (toastElapsedMs >= fadeOutStart);
        if (wasAnimating || nowAnimating) {
            uiDirty = true;
            needsRender = true;
        }
    }

    void updateHudOverlay(const int vpW, const int vpH) {
        if (hudMaterialInstance == nullptr || engine == nullptr || scene == nullptr || vpW <= 0 || vpH <= 0) {
            return;
        }
        std::string text;
        float opacity = 0.0f;

        if (hudPinned) {
            text = buildPinnedHudText();
            opacity = 1.0f;
        } else if (isSelectedThumbRendering()) {
            text = "Rendering thumbnail...";
            opacity = 0.92f;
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

            filament::Texture* oldTex = nullptr;
            if (hudTexture == nullptr || text != lastRenderedHudText || pillW != lastHudPillW) {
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

                oldTex = hudTexture;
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
                lastHudPillW = pillW;
            }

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

    void applyExplorerRoundedCorners() {
        const bool wantRound = thumbnailMode && !explorerMaximized;
        windowHost.setRoundedCorners(0, wantRound);
        windowHost.setRoundedCorners(1, wantRound);
    }

    void applyBackgroundClearColors() {
        const bool pureBlack = !thumbnailMode && !showingEmptyMessage && blackBackground;
        if (materialInstance != nullptr) {
            materialInstance->setParameter("background",
                    pureBlack ? float3{0.0f, 0.0f, 0.0f} : float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
        }
        if (thumbMaterialInstance != nullptr) {
            auto srgbToLinearExact = [](const float s) -> float {
                return (s <= 0.04045f) ? (s / 12.92f) : std::pow((s + 0.055f) / 1.055f, 2.4f);
            };
            const float cr = srgbToLinearExact(explorerTheme.contentBg.rf());
            const float cg = srgbToLinearExact(explorerTheme.contentBg.gf());
            const float cb = srgbToLinearExact(explorerTheme.contentBg.bf());
            thumbMaterialInstance->setParameter("background", float3{cr, cg, cb});
        }
        thumbCache.setBackdropRgb(explorerTheme.contentBg.r, explorerTheme.contentBg.g, explorerTheme.contentBg.b);

        filament::Renderer::ClearOptions clear;
        if (thumbnailMode) {
            clear.clearColor = {
                explorerTheme.contentBg.rf(),
                explorerTheme.contentBg.gf(),
                explorerTheme.contentBg.bf(),
                1.0f
            };
        } else {
            clear.clearColor = pureBlack
                    ? filament::math::float4{0.0f, 0.0f, 0.0f, 1.0f}
                    : filament::math::float4{CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f};
        }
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
            if (uiBuilt && !uiInScene) {
                scene->addEntity(uiEntity);
                uiInScene = true;
            }
        } else {
            if (thumbGridInScene) {
                scene->remove(thumbGridEntity);
                thumbGridInScene = false;
            }
            if (uiInScene) {
                scene->remove(uiEntity);
                uiInScene = false;
            }
            if (hasActiveToast() || modalActive) {
                uiDirty = true;
            }
            if ((hasLoadedImage || showingEmptyMessage) && !quadInScene) {
                scene->addEntity(quadEntity);
                quadInScene = true;
            }
        }
        applyExplorerRoundedCorners();
    }

    void populateThumbAspectRatios(const bool probeUncachedImages = false) {
        thumbAspectRatios.assign(thumbFiles.size(), 1.0f);
        int probedCount = 0;
        for (size_t i = 0; i < thumbFiles.size(); i++) {
            if (isThumbDirectory(i)) {
                thumbAspectRatios[i] = 1.0f;
                continue;
            }
            if (const auto slotIt = thumbFileToSlot.find(i); slotIt != thumbFileToSlot.end()) {
                const ThumbGpuSlot& slot = thumbGpuSlots[slotIt->second];
                if (slot.isFullFrameThumb && slot.width > 0 && slot.height > 0) {
                    const float ar = std::clamp(
                            static_cast<float>(slot.width) / static_cast<float>(slot.height), 0.45f, 2.8f);
                    thumbAspectRatios[i] = ar;
                    if (shared != nullptr && !slot.pathKey.empty()) {
                        shared->aspectRatioCache[slot.pathKey] = ar;
                    }
                    continue;
                }
            }
            const std::string key = utf8FromPath(thumbFiles[i]);
            if (shared != nullptr) {
                if (const auto it = shared->aspectRatioCache.find(key); it != shared->aspectRatioCache.end()) {
                    thumbAspectRatios[i] = it->second;
                    continue;
                }
            }
            if (probeUncachedImages && probedCount < 180 && FolderIndex::isSupportedImageExtension(thumbFiles[i])) {
                int w = 0, h = 0, ch = 0;
                if (probeImageDimensions(thumbFiles[i], w, h, ch) && w > 0 && h > 0) {
                    const float ar = std::clamp(
                            static_cast<float>(w) / static_cast<float>(h), 0.45f, 2.8f);
                    thumbAspectRatios[i] = ar;
                    if (shared != nullptr) {
                        shared->aspectRatioCache[key] = ar;
                    }
                }
                probedCount++;
            }
        }
        thumbAspectGen++;
        cachedGalleryValid = false;
    }

    ThumbGridMetrics computeThumbMetrics(const int fbWidth, const int fbHeight) const {
        const int gx = explorerRegions.gridRect.valid()
                ? std::max(0, static_cast<int>(std::lround(explorerRegions.gridRect.x0)))
                : 0;
        const int gy = explorerRegions.gridRect.valid()
                ? std::max(0, static_cast<int>(std::lround(explorerRegions.gridRect.y0)))
                : 0;
        const int gw = explorerRegions.gridRect.valid()
                ? std::max(1, static_cast<int>(std::lround(explorerRegions.gridRect.width())))
                : std::max(1, fbWidth);
        const int gh = explorerRegions.gridRect.valid()
                ? std::max(1, static_cast<int>(std::lround(explorerRegions.gridRect.height())))
                : std::max(1, fbHeight);
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;

        if (thumbGalleryMode) {
            if (cachedGalleryValid &&
                cachedGalleryFbW == fbWidth &&
                cachedGalleryFbH == fbHeight &&
                cachedGalleryGridX == gx &&
                cachedGalleryGridW == gw &&
                cachedGalleryGridH == gh &&
                cachedGalleryCellSize == thumbLayout.cellSize &&
                cachedGalleryChrome == explorerChromeVisible &&
                cachedGalleryFolderGen == thumbFolderGen &&
                cachedGalleryAspectGen == thumbAspectGen &&
                cachedGalleryFileCount == thumbFiles.size() &&
                cachedGalleryDirCount == thumbDirCount) {
                return cachedGalleryMetrics;
            }

            auto buildGalleryWithReserve = [&](const int rightReserve) {
                ThumbGridMetrics m;
                m.fbWidth = std::max(1, fbWidth);
                m.fbHeight = std::max(1, fbHeight);
                m.gridX = gx;
                m.gridY = gy;
                m.gridW = gw;
                m.gridH = gh;
                m.galleryMode = true;
                m.stepX = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
                m.stepY = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
                m.gridLeft = gx + pad;

                const float gap = static_cast<float>(thumbLayout.thumbGap);
                const float targetH = static_cast<float>(thumbLayout.cellSize);
                const float usableW = std::max(targetH, static_cast<float>(gw - 2 * pad - rightReserve));
                m.cols = std::max(1, static_cast<int>(std::floor((usableW + gap) / (targetH + gap))));
                m.visibleRows = std::max(1, static_cast<int>(std::floor((static_cast<float>(gh - 2 * pad) + gap) / (targetH + gap))));

                const size_t n = thumbFiles.size();
                m.tiles.resize(n);
                float curY = static_cast<float>(pad);

                auto emitRow = [&](const size_t start, const size_t end, const float rowH, const bool justifyToEdge) {
                    if (end <= start) return;
                    const int rowIdx = static_cast<int>(m.rowSpans.size());
                    const float hRounded = std::max(40.0f, std::round(rowH));
                    float x = static_cast<float>(m.gridLeft);
                    const float rightEdge = static_cast<float>(m.gridLeft) + usableW;
                    for (size_t i = start; i < end; i++) {
                        const float ar = (i < thumbAspectRatios.size()) ? thumbAspectRatios[i] : 1.0f;
                        float w = std::max(36.0f, std::round(ar * hRounded));
                        if (justifyToEdge && i + 1 == end) {
                            w = std::max(36.0f, rightEdge - x);
                        }
                        m.tiles[i] = {x, curY, w, hRounded, rowIdx};
                        x += w + gap;
                    }
                    m.rowSpans.push_back({start, end, curY, curY + hRounded});
                    curY += hRounded + gap;
                };

                // Folders and files flow together continuously in Google Photos-style justified rows
                // (folders first at 1:1 aspect ratio, followed immediately by files with no blank gap).
                size_t rowStart = 0;
                float sumAr = 0.0f;
                for (size_t i = 0; i < n; i++) {
                    const float ar = (i < thumbAspectRatios.size()) ? thumbAspectRatios[i] : 1.0f;
                    sumAr += ar;
                    const size_t count = i - rowStart + 1;
                    const float naturalW = sumAr * targetH + static_cast<float>(count - 1) * gap;
                    if (naturalW >= usableW) {
                        const float availForMedia = std::max(48.0f, usableW - static_cast<float>(count - 1) * gap);
                        const float exactH = std::clamp(availForMedia / std::max(0.2f, sumAr),
                                targetH * 0.56f, targetH * 1.48f);
                        emitRow(rowStart, i + 1, exactH, /*justifyToEdge=*/true);
                        rowStart = i + 1;
                        sumAr = 0.0f;
                    }
                }
                if (rowStart < n) {
                    const size_t count = n - rowStart;
                    const float naturalW = sumAr * targetH + static_cast<float>(count - 1) * gap;
                    // If the final row is nearly full (>82%), gently justify it; otherwise keep targetH.
                    if (naturalW >= usableW * 0.82f) {
                        const float availForMedia = std::max(48.0f, usableW - static_cast<float>(count - 1) * gap);
                        const float exactH = std::clamp(availForMedia / std::max(0.2f, sumAr),
                                targetH * 0.72f, targetH * 1.25f);
                        emitRow(rowStart, n, exactH, /*justifyToEdge=*/true);
                    } else {
                        emitRow(rowStart, n, targetH, /*justifyToEdge=*/false);
                    }
                }

                m.rows = static_cast<int>(m.rowSpans.size());
                const double contentH = m.rowSpans.empty()
                        ? static_cast<double>(gh)
                        : static_cast<double>(m.rowSpans.back().y1 + static_cast<float>(pad));
                m.maxScrollY = std::max(0.0, contentH - static_cast<double>(gh));
                return m;
            };

            ThumbGridMetrics noBar = buildGalleryWithReserve(0);
            ThumbGridMetrics finalM = (noBar.maxScrollY <= 0.0)
                    ? std::move(noBar)
                    : buildGalleryWithReserve(thumbLayout.scrollbarSpace());
            cachedGalleryMetrics = finalM;
            cachedGalleryValid = true;
            cachedGalleryFbW = fbWidth;
            cachedGalleryFbH = fbHeight;
            cachedGalleryGridX = gx;
            cachedGalleryGridW = gw;
            cachedGalleryGridH = gh;
            cachedGalleryCellSize = thumbLayout.cellSize;
            cachedGalleryChrome = explorerChromeVisible;
            cachedGalleryFolderGen = thumbFolderGen;
            cachedGalleryAspectGen = thumbAspectGen;
            cachedGalleryFileCount = thumbFiles.size();
            cachedGalleryDirCount = thumbDirCount;
            return finalM;
        }

        auto layoutWithReserve = [&](const int rightReserve) {
            ThumbGridMetrics m;
            m.fbWidth = std::max(1, fbWidth);
            m.fbHeight = std::max(1, fbHeight);
            m.gridX = gx;
            m.gridY = gy;
            m.gridW = gw;
            m.gridH = gh;
            m.stepX = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);
            m.stepY = std::max(1, thumbLayout.cellSize + thumbLayout.thumbGap);

            const int usableW = std::max(thumbLayout.cellSize, gw - 2 * pad - rightReserve);
            m.cols = std::max(1, (usableW + thumbLayout.thumbGap) / m.stepX);
            const int totalGridW = m.cols * thumbLayout.cellSize + (m.cols - 1) * thumbLayout.thumbGap;
            m.gridLeft = gx + (explorerChromeVisible
                    ? pad
                    : std::max(pad, (gw - rightReserve - totalGridW) / 2));

            m.rows = thumbFiles.empty()
                    ? 0
                    : static_cast<int>((thumbFiles.size() + static_cast<size_t>(m.cols) - 1) / static_cast<size_t>(m.cols));
            m.visibleRows = std::max(1, (gh - 2 * pad + thumbLayout.thumbGap) / m.stepY);

            const int contentH = m.rows == 0
                    ? gh
                    : (2 * pad + m.rows * thumbLayout.cellSize + std::max(0, m.rows - 1) * thumbLayout.thumbGap);
            m.maxScrollY = std::max(0.0, static_cast<double>(contentH - gh));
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
        if (explorerRegions.gridRect.valid() &&
            !explorerRegions.gridRect.contains(static_cast<float>(clientX), static_cast<float>(clientY))) {
            return -1;
        }

        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
        const double contentY = static_cast<double>(clientY - m.gridY) + thumbScrollY;
        if (m.galleryMode) {
            int firstRow = 0, lastRow = -1;
            m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
            const float px = static_cast<float>(clientX);
            const float py = static_cast<float>(contentY);
            for (int row = firstRow; row <= lastRow; row++) {
                size_t rStart = 0, rEnd = 0;
                m.rowRange(row, thumbFiles.size(), rStart, rEnd);
                for (size_t idx = rStart; idx < rEnd; idx++) {
                    const ThumbTileBox b = m.tileAt(idx, thumbLayout.cellSize, pad);
                    if (px >= b.x && px < b.x + b.w && py >= b.y && py < b.y + b.h) {
                        return static_cast<int>(idx);
                    }
                }
            }
            return -1;
        }
        const int relX = clientX - m.gridLeft;
        const double relY = contentY - pad;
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
                label, std::max(18, dim / 12), false, textR, textG, textB, true);
        return rgba;
    }

    void uploadThumbPlaceholderLayer(const uint32_t layer, const std::vector<uint8_t>& rgba) {
        auto mips = ThumbCache::buildMipChain(
                rgba.data(), ThumbCache::MAX_THUMB_DIM, ThumbCache::MAX_THUMB_DIM, /*opaqueEdgeClamp=*/true);
        for (uint8_t level = 0; level < mips.size(); level++) {
            auto& m = mips[level];
            auto* kept = new std::vector<uint8_t>(std::move(m.rgba));
            filament::Texture::PixelBufferDescriptor buffer(
                    kept->data(),
                    kept->size(),
                    filament::Texture::Format::RGBA,
                    filament::Texture::Type::UBYTE,
                    [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
                    kept);
            thumbArrayTexture->setImage(*engine, level,
                    0, 0, layer,
                    static_cast<uint32_t>(m.width),
                    static_cast<uint32_t>(m.height),
                    1,
                    std::move(buffer));
        }
    }

    void ensureThumbResourcesInitialized() {
        if (thumbArrayTexture != nullptr) return;

        thumbArrayTexture = filament::Texture::Builder()
                .width(ThumbCache::MAX_THUMB_DIM)
                .height(ThumbCache::MAX_THUMB_DIM)
                .depth(THUMB_GPU_SLOTS)
                .levels(ThumbCache::THUMB_MIP_LEVELS)
                .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
                .format(filament::Texture::InternalFormat::SRGB8_A8)
                .build(*engine);

        static const std::vector<uint8_t> kLoadingPlaceholder = renderThumbPlaceholderRgba(
                ThumbCache::MAX_THUMB_DIM, "Rendering...",
                28, 31, 37, 46, 51, 61, 168, 178, 194);
        static const std::vector<uint8_t> kFailedPlaceholder = renderThumbPlaceholderRgba(
                ThumbCache::MAX_THUMB_DIM, "Unavailable",
                44, 24, 26, 72, 38, 42, 204, 150, 154);
        uploadThumbPlaceholderLayer(THUMB_LOADING_LAYER, kLoadingPlaceholder);
        uploadThumbPlaceholderLayer(THUMB_FAILED_LAYER, kFailedPlaceholder);

        thumbMaterialInstance = shared->thumbMaterial->createInstance();
        thumbMaterialInstance->setParameter("background", float3{CLEAR_LINEAR, CLEAR_LINEAR, CLEAR_LINEAR});
        thumbMaterialInstance->setParameter("thumbs", thumbArrayTexture, thumbArraySampler());

        thumbGridEntity = utils::EntityManager::get().create();
        thumbCache.start();
    }

    static std::string formatByteSizeShort(const uint64_t bytes) {
        char buf[64];
        if (bytes < 1024u) {
            std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
        } else if (bytes < 1024u * 1024u) {
            std::snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(bytes) / 1024.0);
        } else if (bytes < 1024u * 1024u * 1024u) {
            std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
        } else {
            std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0));
        }
        return buf;
    }

    static WindowRect defaultExplorerWindowRect(const MonitorBounds& monitor) {
        const int targetW = std::clamp(static_cast<int>(std::lround(monitor.width * 0.78)), 640, monitor.width);
        const int targetH = std::clamp(static_cast<int>(std::lround(monitor.height * 0.78)), 440, monitor.height);
        return {
            monitor.x + (monitor.width - targetW) / 2,
            monitor.y + (monitor.height - targetH) / 2,
            targetW,
            targetH
        };
    }

    void syncUiFontTextureIfNeeded() {
        if (shared != nullptr) {
            shared->syncUiFontTextureForAllWindows(this);
        }
    }

    int getOrLoadNavIconLayer(const platform::NavNode& node) {
        return shared != nullptr ? shared->getOrLoadNavIconLayer(node) : -1;
    }

    void ensureNavTreeLoaded() {
        if (navInitialized || shared == nullptr) return;
        shared->ensureTemplateNavTreeLoaded();
        navRoots = shared->templateNavRoots;
        navInitialized = true;
        navRowsCacheDirty = true;
    }

    NavTreeItem* findNavTreeItem(std::vector<NavTreeItem>& items, const uint64_t nodeId) {
        for (NavTreeItem& item : items) {
            if (item.node.id == nodeId) return &item;
            if (NavTreeItem* found = findNavTreeItem(item.children, nodeId)) return found;
        }
        return nullptr;
    }

    void flattenNavTree(
            const std::vector<NavTreeItem>& items,
            const std::filesystem::path& activeDir,
            std::vector<ExplorerNavRow>& out) {
        for (const NavTreeItem& item : items) {
            ExplorerNavRow row;
            row.nodeId = item.node.id;
            row.label = item.node.label;
            row.fsPath = item.node.fsPath;
            row.depth = item.depth;
            row.hasChildren = item.node.hasChildren;
            row.expanded = item.expanded;
            row.isPinned = item.node.isPinned;
            row.isVirtualLink = item.node.isVirtualLink;
            row.selected = !activeDir.empty() && !item.node.fsPath.empty() && pathsEqual(item.node.fsPath, activeDir);
            if (shared != nullptr) {
                if (const auto it = shared->navIconKeyToLayer.find(
                        !item.node.iconKey.empty() ? item.node.iconKey : ("node:" + std::to_string(item.node.id)));
                    it != shared->navIconKeyToLayer.end()) {
                    row.iconLayer = it->second;
                }
            }
            out.push_back(std::move(row));
            if (item.expanded && !item.children.empty()) {
                flattenNavTree(item.children, activeDir, out);
            }
        }
    }

    static std::vector<ExplorerBreadcrumb> buildBreadcrumbsForPath(const std::filesystem::path& dirPath) {
        std::vector<ExplorerBreadcrumb> crumbs;
        if (dirPath.empty()) return crumbs;
        std::filesystem::path acc;
        for (const std::filesystem::path& part : dirPath) {
            const std::string s = utf8FromPath(part);
            if (s.empty() || s == "\\" || s == "/") {
                acc /= part;
                continue;
            }
            acc /= part;
            std::filesystem::path target = acc;
            // Ensure Windows drive roots keep their trailing separator ("C:\") for directory validity.
            if (s.size() == 2 && s[1] == ':') {
                target = pathFromUtf8(s + "\\");
                acc = target;
            }
            crumbs.push_back({s, target});
        }
        return crumbs;
    }

    static std::string folderDisplayName(const std::filesystem::path& dirPath) {
        if (dirPath.empty()) return "Explorer";
        const std::filesystem::path clean = stripTrailingSeparators(dirPath);
        const std::string name = utf8FromPath(clean.filename());
        if (!name.empty()) return name;
        return utf8FromPath(clean);
    }

    void ensureUiResourcesInitialized() {
        if (engine == nullptr || shared == nullptr) return;
        const float dpi = windowHost.windowDpiScale(activeSlot);
        shared->ensureUiSharedInitialized(dpi);
        if (uiMaterialInstance == nullptr) {
            explorerTheme = ExplorerTheme::fromWindowsSystem();
            uiMaterialInstance = shared->uiMaterial->createInstance();
            filament::TextureSampler sampler(
                    filament::TextureSampler::MinFilter::LINEAR,
                    filament::TextureSampler::MagFilter::LINEAR,
                    filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
            uiMaterialInstance->setParameter("iconAtlas", shared->uiIconArrayTexture, sampler);
            if (shared->uiFontTexture != nullptr) {
                uiMaterialInstance->setParameter("fontAtlas", shared->uiFontTexture, sampler);
            }
            uiEntity = utils::EntityManager::get().create();
        }
        syncUiFontTextureIfNeeded();
        ensureNavTreeLoaded();
    }

    void syncActiveTabState(const std::filesystem::path& dir) {
        if (explorerTabs.empty()) {
            ExplorerTab t;
            t.directory = dir;
            explorerTabs.push_back(std::move(t));
            activeTabIndex = 0;
        } else if (activeTabIndex >= explorerTabs.size()) {
            activeTabIndex = explorerTabs.size() - 1;
        }
        ExplorerTab& tab = explorerTabs[activeTabIndex];
        tab.directory = dir;
        tab.favoritesOnly = thumbFavoritesOnly;
        tab.scrollY = thumbScrollY;
        if (thumbSelected < thumbFiles.size()) {
            tab.selectedPath = thumbFiles[thumbSelected];
        } else {
            tab.selectedPath.clear();
        }
    }

    const std::string& cachedThumbFilenameUtf8(const size_t idx) {
        if (thumbFilenamesUtf8.size() != thumbFiles.size()) {
            thumbFilenamesUtf8.assign(thumbFiles.size(), {});
        }
        std::string& cached = thumbFilenamesUtf8[idx];
        if (cached.empty() && idx < thumbFiles.size()) {
            cached = utf8FromPath(thumbFiles[idx].filename());
        }
        return cached;
    }

    void prepareExplorerStateAndRegions(const int fbWidth, const int fbHeight) {
        ensureUiResourcesInitialized();
        const float dpi = windowHost.windowDpiScale(activeSlot);
        const std::filesystem::path curDir = activeFolderPath();
        syncActiveTabState(curDir);

        explorerState.chromeVisible = explorerChromeVisible;
        explorerState.maximized = explorerMaximized;
        explorerState.focused = explorerFocused;
        explorerState.captionsVisible = thumbCaptionsVisible;
        explorerState.galleryMode = thumbGalleryMode;
        explorerState.favoritesOnly = thumbFavoritesOnly;
        explorerState.hasSelection = !thumbFiles.empty() && thumbSelected < thumbFiles.size();
        explorerState.canDedupe = folderIndex.isReady() && folderIndex.imageCount() >= 2;
        explorerState.hasFolderFavorites = !favoritesInCurrentFolder().empty();
        explorerState.sortOrder = (folderIndex.sortOrder() == FolderSortOrder::Name) ? 1 : 0;
        explorerState.thumbCellSize = thumbLayout.cellSize;
        explorerState.openDropdown = openDropdown;
        explorerState.filterType = thumbFilterType;
        explorerState.filterOrient = thumbFilterOrient;
        explorerState.filterColor = thumbFilterColor;
        explorerState.similarReviewActive = similarReviewActive;
        explorerState.similarLowerResCount = similarLowerResPaths.size();
        explorerState.searchQuery = searchQuery;
        explorerState.searchFocused = searchFocused;
        explorerState.searchCaretPos = std::min(searchCaretPos, searchQuery.size());
        if (searchFocused) {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - searchCaretEpoch).count();
            explorerState.searchCaretVisible = ((ms / 530) % 2) == 0;
            lastSearchCaretVisible = explorerState.searchCaretVisible;
        } else {
            explorerState.searchCaretVisible = false;
        }
        explorerState.navPaneWidthDip = navPaneWidthDip;
        explorerState.navScrollY = navScrollY;
        explorerState.navScrollbarDragging = navScrollbarDragging;
        explorerState.gridScrollY = thumbScrollY;
        explorerState.gridScrollbarDragging = gridScrollbarDragging;
        explorerState.pressed = explorerPressedHit;
        explorerState.draggingTabIndex = tabDragging ? static_cast<int>(tabDragIndex) : -1;
        explorerState.draggingTabOffsetX = tabDragging ? tabDragOffsetX : 0.0f;

        const ExplorerTab& activeTab = explorerTabs[activeTabIndex];
        explorerState.canGoBack = !activeTab.backHistory.empty();
        explorerState.canGoForward = !activeTab.forwardHistory.empty();
        const std::filesystem::path parentDir = curDir.empty() ? std::filesystem::path{} : stripTrailingSeparators(curDir.parent_path());
        explorerState.canGoUp = !parentDir.empty() && !pathsEqual(parentDir, curDir);

        if (cachedBreadcrumbDir.empty() || !pathsEqual(cachedBreadcrumbDir, curDir)) {
            cachedBreadcrumbDir = curDir;
            explorerState.activeFolderName = folderDisplayName(curDir);
            explorerState.breadcrumbs = buildBreadcrumbsForPath(curDir);
        }

        // Only rebuild tab views if count, active index, or any tab directory/icon changed.
        const int folderIconLayer = shared != nullptr ? shared->defaultFolderIconLayer : -1;
        bool tabsNeedRebuild = explorerState.tabs.size() != explorerTabs.size();
        if (!tabsNeedRebuild) {
            for (size_t i = 0; i < explorerTabs.size(); i++) {
                if (explorerState.tabs[i].active != (i == activeTabIndex) ||
                    explorerState.tabs[i].iconLayer != folderIconLayer ||
                    explorerState.tabs[i].directory != explorerTabs[i].directory) {
                    tabsNeedRebuild = true;
                    break;
                }
            }
        }
        if (tabsNeedRebuild) {
            explorerState.tabs.clear();
            explorerState.tabs.reserve(explorerTabs.size());
            for (size_t i = 0; i < explorerTabs.size(); i++) {
                ExplorerTabView tv;
                tv.title = folderDisplayName(explorerTabs[i].directory);
                tv.directory = explorerTabs[i].directory;
                tv.active = (i == activeTabIndex);
                tv.iconLayer = folderIconLayer;
                explorerState.tabs.push_back(std::move(tv));
            }
        }

        if (navRowsCacheDirty || cachedNavActiveDir.empty() != curDir.empty() ||
            (!curDir.empty() && !pathsEqual(cachedNavActiveDir, curDir))) {
            explorerState.navRows.clear();
            flattenNavTree(navRoots, curDir, explorerState.navRows);
            cachedNavActiveDir = curDir;
            navRowsCacheDirty = false;
        }

        // Status bar text (cache selected file size query so resize does zero disk I/O!).
        std::string leftStatus = std::to_string(thumbFiles.size()) + (thumbFiles.size() == 1 ? " item" : " items");
        if (similarReviewActive) {
            leftStatus += "  |  Similar: " + std::to_string(similarGroupCount) +
                    (similarGroupCount == 1 ? " group" : " groups") + " (Esc to exit)";
        } else if (explorerState.hasActiveFilter()) {
            static constexpr const char* kColorNames[10] = {
                "", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "Dark", "Light"
            };
            std::string tag;
            if (!searchQuery.empty()) tag += "\"" + searchQuery + "\"";
            if (thumbFilterType != ExplorerFilterType::All) {
                if (!tag.empty()) tag += ", ";
                tag += (thumbFilterType == ExplorerFilterType::Images) ? "Images"
                        : (thumbFilterType == ExplorerFilterType::Videos) ? "Videos"
                        : (thumbFilterType == ExplorerFilterType::Animated) ? "Animated" : "Folders";
            }
            if (thumbFilterOrient != ExplorerOrientationFilter::Any) {
                if (!tag.empty()) tag += ", ";
                tag += (thumbFilterOrient == ExplorerOrientationFilter::Landscape) ? "Landscape"
                        : (thumbFilterOrient == ExplorerOrientationFilter::Portrait) ? "Portrait" : "Square";
            }
            if (thumbFilterColor >= 1 && thumbFilterColor <= 9) {
                if (!tag.empty()) tag += ", ";
                tag += kColorNames[thumbFilterColor];
            }
            if (thumbFavoritesOnly) {
                if (!tag.empty()) tag += ", ";
                tag += "Favorites";
            }
            if (!tag.empty()) leftStatus += "  [Filter: " + tag + "]";
        }
        if (thumbSelected < thumbFiles.size()) {
            const std::filesystem::path& sel = thumbFiles[thumbSelected];
            leftStatus += "  |  " + cachedThumbFilenameUtf8(thumbSelected);
            if (!isThumbDirectory(thumbSelected)) {
                if (cachedStatusFolderGen != thumbFolderGen || cachedStatusPath != sel) {
                    cachedStatusPath = sel;
                    cachedStatusFolderGen = thumbFolderGen;
                    cachedStatusSizeSuffix.clear();
                    const platform::FileTimes ft = platform::queryFileTimes(sel);
                    if (ft.valid) {
                        cachedStatusSizeSuffix = "  (" + formatByteSizeShort(ft.sizeBytes) + ")";
                    }
                }
                leftStatus += cachedStatusSizeSuffix;
            }
        }
        explorerState.statusLeftText = std::move(leftStatus);
        explorerState.statusRightText = std::to_string(thumbLayout.cellSize) + "px";

        explorerRegions = computeExplorerRegions(fbWidth, fbHeight, dpi, explorerTheme, explorerState, shared->uiFont);
        const ThumbGridMetrics gm = computeThumbMetrics(fbWidth, fbHeight);
        explorerState.gridMaxScrollY = gm.maxScrollY;
        explorerState.gridViewportH = static_cast<double>(gm.gridH);
        explorerState.gridScrollY = std::clamp(thumbScrollY, 0.0, gm.maxScrollY);
        updateExplorerGridScrollbar(explorerRegions, explorerState);
        navScrollY = std::clamp(navScrollY, 0.0f, explorerRegions.navMaxScrollY);
        explorerState.navScrollY = navScrollY;
    }

    void tryConfirmActiveModal() {
        if (!modalActive) return;
        if (modalState.config.hasInput && modalValidator) {
            const std::string err = modalValidator(modalState.inputText);
            if (!err.empty()) {
                modalState.errorText = err;
                uiDirty = true;
                needsRender = true;
                return;
            }
        }
        modalState.accepted = true;
        modalState.finished = true;
    }

    bool runModalDialog(
            ModalDialogConfig cfg,
            std::function<std::string(const std::string&)> validator = nullptr) {
        if (activeWindow() == nullptr) return false;
        stopVideoPreview();
        ensureUiResourcesInitialized();

        modalState.init(std::move(cfg));
        modalValidator = std::move(validator);
        modalActive = true;
        resetCursorIdle(true);
        windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
        uiDirty = true;
        needsRender = true;
        renderSlot(active());

        while (modalActive && !modalState.finished && !closeRequested &&
               !glfwWindowShouldClose(slots[0].window) &&
               !glfwWindowShouldClose(slots[1].window)) {
            if (modalState.config.hasInput) {
                uiDirty = true;
                needsRender = true;
            }
            if (needsRender) {
                renderSlot(active());
            }
            if (shared != nullptr) {
                for (auto& other : shared->windows) {
                    if (other.get() != this && other->needsRender) {
                        other->renderSlot(other->active());
                    }
                }
            }
            glfwWaitEventsTimeout(modalState.config.hasInput ? 0.08 : 0.05);
        }

        const bool accepted = modalState.accepted;
        modalActive = false;
        modalValidator = nullptr;
        windowHost.setCursorShape(activeSlot, platform::CursorShape::Arrow);
        resetCursorIdle(true);
        if (!thumbnailMode && uiInScene) {
            scene->remove(uiEntity);
            uiInScene = false;
        }
        uiDirty = true;
        needsRender = true;
        renderSlot(active());
        return accepted;
    }

    bool showConfirmModal(
            const ModalTone tone,
            const std::string& title,
            const std::string& message,
            const std::string& confirmLabel,
            const std::string& cancelLabel = "Cancel") {
        ModalDialogConfig cfg;
        cfg.tone = tone;
        cfg.title = title;
        cfg.message = message;
        cfg.confirmLabel = confirmLabel;
        cfg.cancelLabel = cancelLabel;
        cfg.hasInput = false;
        return runModalDialog(std::move(cfg));
    }

    std::optional<std::string> showInputModal(
            const ModalTone tone,
            const std::string& title,
            const std::string& message,
            const std::string& initialValue,
            const bool selectStemOnly,
            const std::string& confirmLabel,
            std::function<std::string(const std::string&)> validator = nullptr) {
        ModalDialogConfig cfg;
        cfg.tone = tone;
        cfg.title = title;
        cfg.message = message;
        cfg.confirmLabel = confirmLabel;
        cfg.cancelLabel = "Cancel";
        cfg.hasInput = true;
        cfg.initialInput = initialValue;
        cfg.selectStemOnly = selectStemOnly;
        if (!runModalDialog(std::move(cfg), std::move(validator))) {
            return std::nullopt;
        }
        return modalState.inputText;
    }

    void rebuildExplorerUiMesh(const int fbWidth, const int fbHeight, const bool alreadyPrepared = false) {
        if (engine == nullptr || scene == nullptr) return;
        if (!thumbnailMode && !modalActive && !hasActiveToast()) {
            if (uiInScene) {
                scene->remove(uiEntity);
                uiInScene = false;
            }
            toastLayout = {};
            uiDirty = false;
            return;
        }
        ensureUiResourcesInitialized();

        const float dpi = windowHost.windowDpiScale(activeSlot);
        int uiOffX = 0, uiOffY = 0, uiW = fbWidth, uiH = fbHeight;
        if (!thumbnailMode && useMonitorBackdropWindow()) {
            activeImageViewportSize(fbWidth, fbHeight, uiOffX, uiOffY, uiW, uiH);
        }

        std::vector<UiVertex> vertices;
        std::vector<uint32_t> indices;

        // If building the UI mesh rasterizes a new glyph/icon, Cobbletext repacks the entire atlas
        // (changing UVs of glyphs emitted earlier in the same pass). Re-emit once when atlasGeneration
        // advances so every vertex UV is guaranteed to match the uploaded atlas texture on Frame 1.
        for (int pass = 0; pass < 2; pass++) {
            const uint64_t genBefore = shared->uiFont.atlasGeneration();
            vertices.clear();
            indices.clear();
            if (thumbnailMode) {
                if (pass == 0 && !alreadyPrepared) {
                    prepareExplorerStateAndRegions(fbWidth, fbHeight);
                }
                explorerState.visibleCaptions = currentVisibleCaptions;
                buildExplorerUiMesh(explorerRegions, explorerTheme, explorerState, shared->uiFont, vertices, indices);
            }
            if (hasActiveToast() && !modalActive) {
                ToastNotification tn;
                tn.tone = toastTone;
                tn.title = toastTitle;
                tn.message = toastMessage;
                currentToastAnim(dpi, tn.opacity, tn.yOffsetPx);
                tn.hovered = toastHovered;
                tn.closeHovered = toastCloseHovered;
                const float toastAreaLeft = (thumbnailMode && explorerChromeVisible && explorerRegions.gridRect.valid())
                        ? explorerRegions.gridRect.x0
                        : 0.0f;
                const float toastAreaRight = (thumbnailMode && explorerChromeVisible && explorerRegions.gridRect.valid())
                        ? explorerRegions.gridRect.x1
                        : static_cast<float>(uiW);
                const float bottomMarginPx = (thumbnailMode && explorerChromeVisible && explorerRegions.statusBar.valid())
                        ? (explorerRegions.statusBar.height() + 18.0f * dpi)
                        : (22.0f * dpi);
                const ToastLayout localLayout = computeToastLayout(
                        uiW, uiH, dpi, toastAreaLeft, toastAreaRight, bottomMarginPx, tn, shared->uiFont);
                appendToastNotificationMesh(
                        uiW, uiH, dpi, localLayout, tn, shared->uiFont, vertices, indices);
                toastLayout = localLayout;
                toastLayout.card.x0 += static_cast<float>(uiOffX);
                toastLayout.card.y0 += static_cast<float>(uiOffY);
                toastLayout.card.x1 += static_cast<float>(uiOffX);
                toastLayout.card.y1 += static_cast<float>(uiOffY);
                toastLayout.closeBtn.x0 += static_cast<float>(uiOffX);
                toastLayout.closeBtn.y0 += static_cast<float>(uiOffY);
                toastLayout.closeBtn.x1 += static_cast<float>(uiOffX);
                toastLayout.closeBtn.y1 += static_cast<float>(uiOffY);
            } else {
                toastLayout = {};
            }
            if (modalActive) {
                modalLayout = computeModalDialogLayout(uiW, uiH, dpi, modalState, shared->uiFont);
                appendModalDialogMesh(modalLayout, explorerTheme, modalState, shared->uiFont, vertices, indices);
            }
            if (shared->uiFont.atlasGeneration() == genBefore) {
                break;
            }
        }
        syncUiFontTextureIfNeeded();

        if (vertices.empty() || indices.empty()) {
            if (uiInScene) {
                scene->remove(uiEntity);
                uiInScene = false;
            }
            uiDirty = false;
            return;
        }

        const auto vertCount = static_cast<uint32_t>(vertices.size());
        const auto idxCount = static_cast<uint32_t>(indices.size());
        vertices.push_back({});

        filament::VertexBuffer* oldVb = nullptr;
        filament::IndexBuffer* oldIb = nullptr;
        bool recreated = false;

        if (uiVertexBuffer == nullptr || vertCount > uiVertexCapacity) {
            oldVb = uiVertexBuffer;
            uiVertexCapacity = std::max(std::bit_ceil(vertCount), 16384u);
            uiVertexBuffer = filament::VertexBuffer::Builder()
                    .vertexCount(uiVertexCapacity + 1)
                    .bufferCount(1)
                    .attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
                            offsetof(UiVertex, x), sizeof(UiVertex))
                    .attribute(filament::VertexAttribute::COLOR, 0, filament::VertexBuffer::AttributeType::FLOAT4,
                            offsetof(UiVertex, r), sizeof(UiVertex))
                    .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
                            offsetof(UiVertex, u), sizeof(UiVertex))
                    .attribute(filament::VertexAttribute::UV1, 0, filament::VertexBuffer::AttributeType::FLOAT2,
                            offsetof(UiVertex, mode), sizeof(UiVertex))
                    .attribute(filament::VertexAttribute::CUSTOM0, 0, filament::VertexBuffer::AttributeType::FLOAT4,
                            offsetof(UiVertex, halfW), sizeof(UiVertex))
                    .build(*engine);
            recreated = true;
        }
        if (uiIndexBuffer == nullptr || idxCount > uiIndexCapacity) {
            oldIb = uiIndexBuffer;
            uiIndexCapacity = std::max(std::bit_ceil(idxCount), 24576u);
            uiIndexBuffer = filament::IndexBuffer::Builder()
                    .indexCount(uiIndexCapacity)
                    .bufferType(filament::IndexBuffer::IndexType::UINT)
                    .build(*engine);
            recreated = true;
        }

        uiVertexBuffer->setBufferAt(*engine, 0, handedOver(std::move(vertices)));
        uiIndexBuffer->setBuffer(*engine, handedOver(std::move(indices)));

        auto& rm = engine->getRenderableManager();
        if (!uiBuilt) {
            filament::Box bounds;
            bounds.set({-1.0f, -1.0f, -0.01f}, {1.0f, 1.0f, 0.01f});
            filament::RenderableManager::Builder(1)
                    .boundingBox(bounds)
                    .material(0, uiMaterialInstance)
                    .geometry(0, filament::RenderableManager::PrimitiveType::TRIANGLES,
                            uiVertexBuffer, uiIndexBuffer, 0, idxCount)
                    .priority(6)
                    .culling(false)
                    .receiveShadows(false)
                    .castShadows(false)
                    .build(*engine, uiEntity);
            uiBuilt = true;
        } else {
            const auto instance = rm.getInstance(uiEntity);
            rm.setGeometryAt(instance, 0, filament::RenderableManager::PrimitiveType::TRIANGLES,
                    uiVertexBuffer, uiIndexBuffer, 0, idxCount);
        }
        if (!uiInScene) {
            scene->addEntity(uiEntity);
            uiInScene = true;
        }
        if (recreated && (oldVb != nullptr || oldIb != nullptr)) {
            engine->flushAndWait();
            if (oldVb != nullptr) engine->destroy(oldVb);
            if (oldIb != nullptr) engine->destroy(oldIb);
        }
        uiDirty = false;
    }

    void ensureSelectedThumbVisible(const int fbWidth, const int fbHeight) {
        if (thumbFiles.empty()) {
            thumbScrollY = 0.0;
            return;
        }
        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
        thumbScrollY = std::clamp(thumbScrollY, 0.0, m.maxScrollY);

        const size_t selIdx = std::min(thumbSelected, thumbFiles.size() - 1);
        const ThumbTileBox box = m.tileAt(selIdx, thumbLayout.cellSize, pad);
        const double tileTop = static_cast<double>(box.y);
        const double tileBottom = static_cast<double>(box.y + box.h);
        if (tileTop - pad < thumbScrollY) {
            thumbScrollY = std::max(0.0, tileTop - pad);
        } else if (tileBottom + pad > thumbScrollY + m.gridH) {
            thumbScrollY = std::min(m.maxScrollY, tileBottom + pad - m.gridH);
        }
    }

    bool allVisibleThumbsReady(const int fbWidth, const int fbHeight) const {
        if (thumbFiles.empty()) return true;
        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
        int firstVisibleRow = 0, lastVisibleRow = -1;
        m.visibleRowRange(thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
        for (int row = firstVisibleRow; row <= lastVisibleRow; row++) {
            size_t rowStart = 0, rowEnd = 0;
            m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
            for (size_t idx = rowStart; idx < rowEnd; idx++) {
                if (thumbFileToSlot.find(idx) == thumbFileToSlot.end() &&
                    thumbFailedIndices.find(idx) == thumbFailedIndices.end()) {
                    return false;
                }
            }
        }
        return true;
    }

    // Decodes and uploads the visible page of thumbnails/icons behind the scenes before
    // revealing the first frame or swapping the double-buffered standby slot.
    void preloadVisibleThumbsBeforePresent(const int fbWidth, const int fbHeight, const int maxWaitMs) {
        if (thumbFiles.empty() || thumbArrayTexture == nullptr) return;
        scheduleVisibleThumbnails(fbWidth, fbHeight);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxWaitMs);
        while (!allVisibleThumbsReady(fbWidth, fbHeight)) {
            while (pollAndUploadCompletedThumbs()) {
                // Drain all completed items immediately.
            }
            if (allVisibleThumbsReady(fbWidth, fbHeight)) break;
            if (!thumbCache.hasFastPendingWork()) break;
            if (std::chrono::steady_clock::now() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        while (pollAndUploadCompletedThumbs()) {
        }
    }

    void scheduleVisibleThumbnails(const int fbWidth, const int fbHeight) {
        if (thumbFiles.empty()) return;
        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
        int firstVisibleRow = 0, lastVisibleRow = -1;
        m.visibleRowRange(thumbScrollY, pad, firstVisibleRow, lastVisibleRow);
        if (lastVisibleRow < firstVisibleRow) return;

        // Skip locking ThumbCache & waking worker threads when a 1px window resize
        // didn't change the visible tile rows, columns, folder generation, or selection.
        if (!thumbQueueDirty &&
            lastScheduledThumbGen == thumbFolderGen &&
            lastScheduledFirstRow == firstVisibleRow &&
            lastScheduledLastRow == lastVisibleRow &&
            lastScheduledCols == m.cols &&
            lastScheduledSelected == thumbSelected) {
            return;
        }
        lastScheduledThumbGen = thumbFolderGen;
        lastScheduledFirstRow = firstVisibleRow;
        lastScheduledLastRow = lastVisibleRow;
        lastScheduledCols = m.cols;
        lastScheduledSelected = thumbSelected;

        // Preload more than a full page ahead and behind so PgDn/PgUp lands on already-uploaded GPU tiles.
        const int lookaheadRows = std::max(4, m.visibleRows + 2);
        const int preFirstRow = std::max(0, firstVisibleRow - lookaheadRows);
        const int preLastRow = std::min(std::max(0, m.rows - 1), lastVisibleRow + lookaheadRows);

        std::vector<size_t> missingVisible;
        std::vector<size_t> missingLookahead;

        auto inspectRow = [&](const int row, const uint64_t tick, std::vector<size_t>& outMissing) {
            size_t rowStart = 0, rowEnd = 0;
            m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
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
            if (done.failed || done.mips.empty() ||
                done.width <= 0 || done.height <= 0 ||
                done.width > ThumbCache::MAX_THUMB_DIM || done.height > ThumbCache::MAX_THUMB_DIM) {
                thumbFailedIndices.insert(done.fileIndex);
                changed = true;
                continue;
            }

            uint32_t slotIdx = 0;
            if (const auto existing = thumbFileToSlot.find(done.fileIndex); existing != thumbFileToSlot.end()) {
                slotIdx = existing->second;
            } else {
                bool foundFree = false;
                uint64_t oldestInactiveTick = UINT64_MAX;
                uint32_t oldestInactiveSlot = 0;
                bool hasInactive = false;
                uint64_t oldestActiveTick = UINT64_MAX;
                uint32_t oldestActiveSlot = 0;
                for (uint32_t i = 0; i < THUMB_DYNAMIC_SLOTS; i++) {
                    if (!thumbGpuSlots[i].occupied) {
                        slotIdx = i;
                        foundFree = true;
                        break;
                    }
                    if (thumbGpuSlots[i].folderGeneration != thumbFolderGen) {
                        if (thumbGpuSlots[i].lastUsedTick < oldestInactiveTick) {
                            oldestInactiveTick = thumbGpuSlots[i].lastUsedTick;
                            oldestInactiveSlot = i;
                            hasInactive = true;
                        }
                    } else if (thumbGpuSlots[i].lastUsedTick < oldestActiveTick) {
                        oldestActiveTick = thumbGpuSlots[i].lastUsedTick;
                        oldestActiveSlot = i;
                    }
                }
                if (!foundFree) {
                    slotIdx = hasInactive ? oldestInactiveSlot : oldestActiveSlot;
                    if (thumbGpuSlots[slotIdx].folderGeneration == thumbFolderGen) {
                        thumbFileToSlot.erase(thumbGpuSlots[slotIdx].fileIndex);
                    }
                }
            }

            thumbLruTick++;
            ThumbGpuSlot& gpuSlot = thumbGpuSlots[slotIdx];
            gpuSlot.occupied = true;
            gpuSlot.folderGeneration = thumbFolderGen;
            gpuSlot.fileIndex = done.fileIndex;
            gpuSlot.pathKey = (done.fileIndex < thumbFiles.size()) ? utf8FromPath(thumbFiles[done.fileIndex]) : std::string{};
            gpuSlot.width = done.width;
            gpuSlot.height = done.height;
            gpuSlot.bottomIsLight = done.bottomIsLight;
            gpuSlot.isFullFrameThumb = done.isFullFrameThumb;
            gpuSlot.lastUsedTick = thumbLruTick;
            thumbFileToSlot[done.fileIndex] = slotIdx;

            if (done.colorMask != 0 && shared != nullptr && !gpuSlot.pathKey.empty()) {
                shared->colorMaskCache[gpuSlot.pathKey] = done.colorMask;
            }
            if (done.isFullFrameThumb && done.width > 0 && done.height > 0) {
                const float ar = std::clamp(
                        static_cast<float>(done.width) / static_cast<float>(done.height), 0.45f, 2.8f);
                if (shared != nullptr && !gpuSlot.pathKey.empty()) {
                    shared->aspectRatioCache[gpuSlot.pathKey] = ar;
                }
                if (done.fileIndex < thumbAspectRatios.size() &&
                    std::abs(thumbAspectRatios[done.fileIndex] - ar) > 0.02f) {
                    thumbAspectRatios[done.fileIndex] = ar;
                    thumbAspectGen++;
                    cachedGalleryValid = false;
                }
            }

            for (uint8_t level = 0; level < done.mips.size(); level++) {
                ThumbMipLevel& m = done.mips[level];
                if (m.width <= 0 || m.height <= 0 || m.rgba.empty()) continue;
                auto* kept = new std::vector<uint8_t>(std::move(m.rgba));
                filament::Texture::PixelBufferDescriptor buffer(
                        kept->data(),
                        kept->size(),
                        filament::Texture::Format::RGBA,
                        filament::Texture::Type::UBYTE,
                        [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
                        kept);
                thumbArrayTexture->setImage(*engine, level,
                        0, 0, slotIdx,
                        static_cast<uint32_t>(m.width), static_cast<uint32_t>(m.height), 1,
                        std::move(buffer));
            }
            changed = true;
        }
        return changed;
    }

    void stopVideoPreview() {
        const bool wasVisual = videoPreviewActive && videoPreviewHasFrame;
        videoPreviewStream.stop();
        audioPreviewStream.stop();
        videoPreviewPending = false;
        videoPreviewActive = false;
        videoPreviewHasFrame = false;
        videoPreviewIsAudio = false;
        videoPreviewFileIndex = SIZE_MAX;
        videoPreviewPath.clear();
        videoPreviewW = 0;
        videoPreviewH = 0;
        if (wasVisual) {
            thumbGridDirty = true;
            needsRender = true;
        }
    }

    void updateVideoHoverTarget(const int hitIndex) {
        if (!thumbnailMode || modalActive || openDropdown != ExplorerDropdownKind::None ||
            tabDragging || tearOffDragActive ||
            navSplitterDragging || navScrollbarDragging || gridScrollbarDragging ||
            hitIndex < 0) {
            if (videoPreviewPending || videoPreviewActive) {
                stopVideoPreview();
            }
            return;
        }
        int curSX = 0, curSY = 0;
        if (!platform::cursorScreenPos(curSX, curSY) ||
            !windowHost.isSlotTopmostAtScreenPoint(activeSlot, curSX, curSY)) {
            if (videoPreviewPending || videoPreviewActive) {
                stopVideoPreview();
            }
            return;
        }
        const size_t idx = static_cast<size_t>(hitIndex);
        if (idx >= thumbFiles.size() || isThumbDirectory(idx)) {
            if (videoPreviewPending || videoPreviewActive) {
                stopVideoPreview();
            }
            return;
        }
        const bool isVid = isSupportedVideoExtension(thumbFiles[idx]);
        const bool isAud = !isVid && isSupportedAudioExtension(thumbFiles[idx]);
        if (!isVid && !isAud) {
            if (videoPreviewPending || videoPreviewActive) {
                stopVideoPreview();
            }
            return;
        }
        // Only play audible audio previews while the epsydo window is focused.
        if (isAud && (activeWindow() == nullptr ||
                glfwGetWindowAttrib(activeWindow(), GLFW_FOCUSED) != GLFW_TRUE)) {
            if (videoPreviewPending || videoPreviewActive) {
                stopVideoPreview();
            }
            return;
        }
        if ((videoPreviewPending || videoPreviewActive) &&
            videoPreviewFileIndex == idx &&
            videoPreviewPath == thumbFiles[idx]) {
            return;
        }
        stopVideoPreview();
        videoPreviewPending = true;
        videoPreviewIsAudio = isAud;
        videoPreviewFileIndex = idx;
        videoPreviewPath = thumbFiles[idx];
        videoHoverStartTime = std::chrono::steady_clock::now();
    }

    void tickVideoPreview() {
        if (!thumbnailMode || modalActive || openDropdown != ExplorerDropdownKind::None ||
            tabDragging || tearOffDragActive ||
            navSplitterDragging || navScrollbarDragging || gridScrollbarDragging) {
            if (videoPreviewPending || videoPreviewActive) {
                stopVideoPreview();
            }
            return;
        }
        if (videoPreviewPending || videoPreviewActive) {
            int curSX = 0, curSY = 0, curCX = 0, curCY = 0;
            if (!platform::cursorScreenPos(curSX, curSY) ||
                !windowHost.isSlotTopmostAtScreenPoint(activeSlot, curSX, curSY) ||
                !windowHost.screenToClient(activeSlot, curSX, curSY, curCX, curCY)) {
                stopVideoPreview();
                return;
            }
            const ExplorerHitResult uiHit = hitTestExplorerUi(
                    explorerRegions, explorerState, static_cast<float>(curCX), static_cast<float>(curCY));
            const int hit = (uiHit.action == ExplorerActionId::GridArea) ? hitTestThumbnail(curCX, curCY) : -1;
            updateVideoHoverTarget(hit);
            if (!videoPreviewPending && !videoPreviewActive) {
                return;
            }
        }

        if (videoPreviewPending) {
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - videoHoverStartTime).count();
            const int64_t dwellMs = videoPreviewIsAudio ? 220 : 180;
            if (elapsedMs < dwellMs) return;

            bool started = false;
            if (videoPreviewIsAudio) {
                started = audioPreviewStream.start(videoPreviewPath, /*frameDim=*/384, /*fps=*/30);
            } else {
                const int maxDim = ThumbCache::MAX_THUMB_DIM;
                int targetW = maxDim & ~1;
                int targetH = std::max(32, ((maxDim * 9) / 16) & ~1);
                if (const auto slotIt = thumbFileToSlot.find(videoPreviewFileIndex); slotIt != thumbFileToSlot.end()) {
                    const ThumbGpuSlot& gs = thumbGpuSlots[slotIt->second];
                    if (gs.isFullFrameThumb && gs.width > 0 && gs.height > 0) {
                        const double scale = std::min(1.0,
                                static_cast<double>(maxDim) / static_cast<double>(std::max(gs.width, gs.height)));
                        targetW = std::clamp(static_cast<int>(std::lround(gs.width * scale)) & ~1, 32, ThumbCache::MAX_THUMB_DIM);
                        targetH = std::clamp(static_cast<int>(std::lround(gs.height * scale)) & ~1, 32, ThumbCache::MAX_THUMB_DIM);
                    }
                }
                started = videoPreviewStream.start(videoPreviewPath, targetW, targetH, 24);
            }
            if (started) {
                videoPreviewPending = false;
                videoPreviewActive = true;
                videoPreviewHasFrame = false;
            } else {
                stopVideoPreview();
            }
            return;
        }

        if (videoPreviewActive) {
            int fw = 0, fh = 0;
            const bool gotFrame = videoPreviewIsAudio
                    ? audioPreviewStream.takeLatestFrame(videoPreviewFrameScratch, fw, fh)
                    : videoPreviewStream.takeLatestFrame(videoPreviewFrameScratch, fw, fh);
            if (gotFrame) {
                if (thumbArrayTexture != nullptr &&
                    fw > 0 && fh > 0 &&
                    fw <= ThumbCache::MAX_THUMB_DIM && fh <= ThumbCache::MAX_THUMB_DIM) {
                    auto mips = ThumbCache::buildMipChain(
                            videoPreviewFrameScratch.data(), fw, fh,
                            /*opaqueEdgeClamp=*/!videoPreviewIsAudio);
                    for (uint8_t level = 0; level < mips.size(); level++) {
                        ThumbMipLevel& m = mips[level];
                        if (m.width <= 0 || m.height <= 0 || m.rgba.empty()) continue;
                        auto* kept = new std::vector<uint8_t>(std::move(m.rgba));
                        filament::Texture::PixelBufferDescriptor buffer(
                                kept->data(),
                                kept->size(),
                                filament::Texture::Format::RGBA,
                                filament::Texture::Type::UBYTE,
                                [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
                                kept);
                        thumbArrayTexture->setImage(*engine, level,
                                0, 0, THUMB_VIDEO_PREVIEW_LAYER,
                                static_cast<uint32_t>(m.width), static_cast<uint32_t>(m.height), 1,
                                std::move(buffer));
                    }
                    if (!videoPreviewHasFrame || videoPreviewW != fw || videoPreviewH != fh) {
                        videoPreviewHasFrame = true;
                        videoPreviewW = fw;
                        videoPreviewH = fh;
                        thumbGridDirty = true;
                    }
                    needsRender = true;
                }
            } else {
                const bool stillRunning = videoPreviewIsAudio
                        ? audioPreviewStream.isRunning()
                        : videoPreviewStream.isRunning();
                if (!stillRunning) {
                    stopVideoPreview();
                }
            }
        }
    }

    bool computeGridScrollbarRects(
            const int fbWidth, const int fbHeight,
            UiRect& outTrack, UiRect& outThumb, double& outMaxScrollY) const {
        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        outMaxScrollY = m.maxScrollY;
        if (m.maxScrollY <= 0.0) {
            outTrack = {};
            outThumb = {};
            return false;
        }
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
        const float trackX0 = static_cast<float>(m.gridX + m.gridW - thumbLayout.scrollbarPad - thumbLayout.scrollbarWidth);
        const float trackX1 = trackX0 + thumbLayout.scrollbarWidth;
        const float trackY0 = static_cast<float>(m.gridY + pad);
        const float trackY1 = static_cast<float>(std::max(m.gridY + pad + 20, m.gridY + m.gridH - pad));
        const float trackH = trackY1 - trackY0;
        const double contentH = m.maxScrollY + m.gridH;
        const float thumbH = std::clamp(static_cast<float>(trackH * (m.gridH / contentH)), 28.0f, trackH);
        const float frac = static_cast<float>(std::clamp(thumbScrollY / m.maxScrollY, 0.0, 1.0));
        const float thumbY0 = trackY0 + frac * (trackH - thumbH);
        outTrack = {trackX0, trackY0, trackX1, trackY1};
        outThumb = {trackX0, thumbY0, trackX1, thumbY0 + thumbH};
        return true;
    }

    void scrollNavToThumbTop(const float desiredThumbY0) {
        const UiRect& tr = explorerRegions.navScrollbarTrack;
        const UiRect& th = explorerRegions.navScrollbarThumb;
        if (!tr.valid() || !th.valid() || explorerRegions.navMaxScrollY <= 0.0f) return;
        const float travel = std::max(1.0f, tr.height() - th.height());
        const float frac = std::clamp((desiredThumbY0 - tr.y0) / travel, 0.0f, 1.0f);
        const float next = frac * explorerRegions.navMaxScrollY;
        if (std::abs(next - navScrollY) > 0.1f) {
            navScrollY = next;
            uiDirty = true;
            needsRender = true;
        }
    }

    void scrollGridToThumbTop(const float desiredThumbY0) {
        const UiRect& tr = explorerRegions.gridScrollbarTrack;
        const UiRect& th = explorerRegions.gridScrollbarThumb;
        if (!tr.valid() || !th.valid() || explorerState.gridMaxScrollY <= 0.0) return;
        const float travel = std::max(1.0f, tr.height() - th.height());
        const double frac = std::clamp(static_cast<double>(desiredThumbY0 - tr.y0) / static_cast<double>(travel), 0.0, 1.0);
        const double next = frac * explorerState.gridMaxScrollY;
        if (std::abs(next - thumbScrollY) > 0.1) {
            thumbScrollY = next;
            thumbQueueDirty = true;
            thumbGridDirty = true;
            uiDirty = true;
            needsRender = true;
        }
    }

    void rebuildThumbGridMesh(const int fbWidth, const int fbHeight) {
        if (thumbArrayTexture == nullptr) return;
        const ThumbGridMetrics m = computeThumbMetrics(fbWidth, fbHeight);
        thumbScrollY = std::clamp(thumbScrollY, 0.0, m.maxScrollY);
        currentVisibleCaptions.clear();

        std::vector<ThumbVertex> vertices;
        std::vector<uint32_t> indices;

        const float clipX0 = static_cast<float>(m.gridX);
        const float clipY0 = static_cast<float>(m.gridY);
        const float clipX1 = static_cast<float>(m.gridX + m.gridW);
        const float clipY1 = static_cast<float>(m.gridY + m.gridH);

        const auto appendQuad = [&](
                float x0, float y0, float x1, float y1,
                const float r, const float g, const float b,
                float u0, float v0, float u1, float v1,
                const float layer, const float textured, const bool clipToGrid = true) {
            if (x1 <= x0 || y1 <= y0) return;
            if (clipToGrid) {
                if (x1 <= clipX0 || x0 >= clipX1 || y1 <= clipY0 || y0 >= clipY1) return;
                const float w = x1 - x0;
                const float h = y1 - y0;
                if (x0 < clipX0) { u0 += (clipX0 - x0) / w * (u1 - u0); x0 = clipX0; }
                if (x1 > clipX1) { u1 -= (x1 - clipX1) / w * (u1 - u0); x1 = clipX1; }
                if (y0 < clipY0) { v0 += (clipY0 - y0) / h * (v1 - v0); y0 = clipY0; }
                if (y1 > clipY1) { v1 -= (y1 - clipY1) / h * (v1 - v0); y1 = clipY1; }
                if (x1 <= x0 || y1 <= y0) return;
            }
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

        // Theme-matched content backdrop across the grid pane.
        const float bgR = explorerTheme.contentBg.rf();
        const float bgG = explorerTheme.contentBg.gf();
        const float bgB = explorerTheme.contentBg.bf();
        appendQuad(0.0f, 0.0f, static_cast<float>(m.fbWidth), static_cast<float>(m.fbHeight),
                bgR, bgG, bgB, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, false);

        bool hasSelectedRect = false;
        float selX0 = 0.0f;
        float selY0 = 0.0f;
        float selX1 = 0.0f;
        float selY1 = 0.0f;
        const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;

        if (!thumbFiles.empty()) {
            int firstRow = 0, lastRow = -1;
            m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);

            const float invAtlas = 1.0f / static_cast<float>(ThumbCache::MAX_THUMB_DIM);

            for (int row = firstRow; row <= lastRow; row++) {
                size_t rowStart = 0, rowEnd = 0;
                m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);

                for (size_t idx = rowStart; idx < rowEnd; idx++) {
                    const ThumbTileBox box = m.tileAt(idx, thumbLayout.cellSize, pad);
                    const float cellX = box.x;
                    const float cellY = static_cast<float>(m.gridY) + box.y - static_cast<float>(thumbScrollY);
                    const float cellW = box.w;
                    const float cellH = box.h;
                    const float innerW = std::max(1.0f, cellW - 2.0f * static_cast<float>(thumbLayout.thumbInset));
                    const float innerH = std::max(1.0f, cellH - 2.0f * static_cast<float>(thumbLayout.thumbInset));

                    if (idx == thumbSelected) {
                        hasSelectedRect = true;
                        selX0 = cellX;
                        selY0 = cellY;
                        selX1 = cellX + cellW;
                        selY1 = cellY + cellH;
                    }

                    const bool failed = thumbFailedIndices.find(idx) != thumbFailedIndices.end();
                    const auto slotIt = thumbFileToSlot.find(idx);
                    const bool loaded = (slotIt != thumbFileToSlot.end());
                    const bool useVideoPreview = (videoPreviewActive && videoPreviewHasFrame &&
                            idx == videoPreviewFileIndex && videoPreviewW > 0 && videoPreviewH > 0);
                    const bool isNonImage = isThumbDirectory(idx) || !FolderIndex::isSupportedImageExtension(thumbFiles[idx]);
                    bool bottomLight = !explorerTheme.darkMode;

                    if (thumbLayout.thumbInset > 0) {
                        const float cardR = failed ? 0.22f : bgR;
                        const float cardG = failed ? 0.11f : bgG;
                        const float cardB = failed ? 0.11f : bgB;
                        appendQuad(
                                cellX, cellY, cellX + cellW, cellY + cellH,
                                cardR, cardG, cardB,
                                0.0f, 0.0f, 0.0f, 0.0f,
                                0.0f, 0.0f);
                    }
                    if (!loaded && !useVideoPreview) {
                        const float phLayer = static_cast<float>(failed ? THUMB_FAILED_LAYER : THUMB_LOADING_LAYER);
                        const float drawS = std::min(innerW, innerH);
                        const float drawX = cellX + (cellW - drawS) * 0.5f;
                        const float drawY = cellY + (cellH - drawS) * 0.5f;
                        const float u0 = 0.5f * invAtlas;
                        const float v0 = 0.5f * invAtlas;
                        const float u1 = (static_cast<float>(ThumbCache::MAX_THUMB_DIM) - 0.5f) * invAtlas;
                        const float v1 = u1;
                        appendQuad(
                                drawX, drawY, drawX + drawS, drawY + drawS,
                                1.0f, 1.0f, 1.0f,
                                u0, v0, u1, v1,
                                phLayer, 1.0f);
                        bottomLight = !explorerTheme.darkMode;
                    }

                    if (loaded || useVideoPreview) {
                        const uint32_t layer = useVideoPreview ? THUMB_VIDEO_PREVIEW_LAYER : slotIt->second;
                        const int srcW = useVideoPreview ? videoPreviewW : thumbGpuSlots[layer].width;
                        const int srcH = useVideoPreview ? videoPreviewH : thumbGpuSlots[layer].height;
                        const bool isSlotFullFrame = useVideoPreview ? !videoPreviewIsAudio : thumbGpuSlots[layer].isFullFrameThumb;
                        const bool slotBottomIsLight = loaded ? thumbGpuSlots[slotIt->second].bottomIsLight : false;
                        bottomLight = !explorerTheme.darkMode;
                        if (srcW > 0 && srcH > 0) {
                            const float texW = static_cast<float>(srcW);
                            const float texH = static_cast<float>(srcH);
                            float drawX = 0.0f;
                            float drawY = 0.0f;
                            float drawW = 0.0f;
                            float drawH = 0.0f;
                            float u0 = 0.0f;
                            float v0 = 0.0f;
                            float u1 = 0.0f;
                            float v1 = 0.0f;

                            // In Justified Gallery mode, full-frame images, videos, & folder collages match their
                            // tile's exact bounds edge-to-edge. In Uniform Grid mode, cover-crop cleanly to square.
                            const bool isDirTile = isThumbDirectory(idx);
                            const bool isFullFrameMedia = (!isNonImage || isSlotFullFrame || isDirTile);
                            const bool useFullFrameCover =
                                    thumbLayout.scaleMode == ThumbScaleMode::Cover && isFullFrameMedia;
                            if (m.galleryMode && isFullFrameMedia) {
                                drawW = innerW;
                                drawH = innerH;
                                drawX = cellX + static_cast<float>(thumbLayout.thumbInset);
                                drawY = cellY + static_cast<float>(thumbLayout.thumbInset);
                                const float maxU = std::max(0.5f, texW - 0.5f);
                                const float maxV = std::max(0.5f, texH - 0.5f);
                                // Center-crop minimally if tile aspect differs slightly (e.g. clamped panorama).
                                const float tileAr = innerW / std::max(1.0f, innerH);
                                const float texAr = texW / std::max(1.0f, texH);
                                float cropW = texW;
                                float cropH = texH;
                                if (texAr > tileAr * 1.01f) {
                                    cropW = texH * tileAr;
                                } else if (texAr < tileAr * 0.99f) {
                                    cropH = texW / tileAr;
                                }
                                const float cropX0 = (texW - cropW) * 0.5f;
                                const float cropY0 = (texH - cropH) * 0.5f;
                                u0 = std::clamp(cropX0, 0.5f, maxU) * invAtlas;
                                v0 = std::clamp(cropY0, 0.5f, maxV) * invAtlas;
                                u1 = std::clamp(cropX0 + cropW, 0.5f, maxU) * invAtlas;
                                v1 = std::clamp(cropY0 + cropH, 0.5f, maxV) * invAtlas;
                            } else if (useFullFrameCover) {
                                drawW = innerW;
                                drawH = innerH;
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
                                const bool isAudioTile =
                                        !isDirTile && isSupportedAudioExtension(thumbFiles[idx]);
                                const bool fillTile = isSlotFullFrame || isAudioTile;
                                const float iconScale = fillTile ? 1.0f : 0.72f;
                                const float boxMaxW = innerW * iconScale;
                                const float boxMaxH = innerH * iconScale;
                                const double scale = std::min(
                                        static_cast<double>(boxMaxW) / static_cast<double>(srcW),
                                        static_cast<double>(boxMaxH) / static_cast<double>(srcH));
                                drawW = static_cast<float>(srcW * scale);
                                drawH = static_cast<float>(srcH * scale);
                                drawX = cellX + (cellW - drawW) * 0.5f;
                                drawY = cellY + (cellH - drawH) * 0.5f - (!fillTile ? 6.0f : 0.0f);
                                u0 = 0.5f * invAtlas;
                                v0 = 0.5f * invAtlas;
                                u1 = (texW - 0.5f) * invAtlas;
                                v1 = (texH - 0.5f) * invAtlas;
                            }

                            // Only flip caption text contrast based on thumbnail brightness when the
                            // drawn graphic actually reaches behind the bottom caption strip.
                            const float captionTopY = cellY + cellH - 24.0f;
                            if (useFullFrameCover || (m.galleryMode && isFullFrameMedia) || (drawY + drawH) > captionTopY) {
                                bottomLight = slotBottomIsLight;
                            }

                            appendQuad(
                                    drawX, drawY, drawX + drawW, drawY + drawH,
                                    1.0f, 1.0f, 1.0f,
                                    u0, v0, u1, v1,
                                    static_cast<float>(layer), 1.0f);
                        }
                    }

                    if (thumbCaptionsVisible) {
                        currentVisibleCaptions.push_back({
                            cellX,
                            cellY,
                            cellX + cellW,
                            cellY + cellH,
                            cachedThumbFilenameUtf8(idx),
                            bottomLight,
                            idx == thumbSelected
                        });
                    }
                }
            }
        }

        // Selection outline around the selected item (uses introspected Windows accent color!).
        if (hasSelectedRect && thumbLayout.thumbBorder > 0) {
            const float b = std::max(static_cast<float>(thumbLayout.thumbBorder), explorerChromeVisible ? 2.0f : 1.0f);
            const float sr = explorerTheme.accent.rf();
            const float sg = explorerTheme.accent.gf();
            const float sb = explorerTheme.accent.bf();
            appendQuad(selX0 - b, selY0 - b, selX1 + b, selY0, sr, sg, sb, 0, 0, 0, 0, 0, 0);
            appendQuad(selX0 - b, selY1, selX1 + b, selY1 + b, sr, sg, sb, 0, 0, 0, 0, 0, 0);
            appendQuad(selX0 - b, selY0, selX0, selY1, sr, sg, sb, 0, 0, 0, 0, 0, 0);
            appendQuad(selX1, selY0, selX1 + b, selY1, sr, sg, sb, 0, 0, 0, 0, 0, 0);
        }

        // Main grid scrollbar is rendered in buildExplorerUiMesh() with slim Win11 Fluent styling & arrows.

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
            thumbVertexCapacity = std::max(std::bit_ceil(vertCount), 4096u);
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
            thumbIndexCapacity = std::max(std::bit_ceil(idxCount), 6144u);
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
        uiDirty = true;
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
                const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
                int firstRow = 0, lastRow = -1;
                m.visibleRowRange(thumbScrollY, pad, firstRow, lastRow);
                const float starSize = std::clamp(static_cast<float>(thumbLayout.cellSize) * 0.14f, 18.0f, 30.0f);
                const float margin = 6.0f;
                const float vpW = static_cast<float>(m.fbWidth);
                const float vpH = static_cast<float>(m.fbHeight);
                const float gridTop = static_cast<float>(m.gridY);
                const float gridBot = static_cast<float>(m.gridY + m.gridH);

                for (int row = firstRow; row <= lastRow; row++) {
                    size_t rowStart = 0, rowEnd = 0;
                    m.rowRange(row, thumbFiles.size(), rowStart, rowEnd);
                    for (size_t idx = rowStart; idx < rowEnd; idx++) {
                        if (isThumbDirectory(idx)) continue;
                        if (!favorites.contains(thumbFiles[idx])) continue;
                        const ThumbTileBox box = m.tileAt(idx, thumbLayout.cellSize, pad);
                        const float cellY = static_cast<float>(m.gridY) + box.y - static_cast<float>(thumbScrollY);
                        const float x1 = box.x + box.w - margin;
                        const float x0 = x1 - starSize;
                        const float y0 = cellY + margin;
                        const float y1 = y0 + starSize;
                        if (y0 < gridTop || y1 > gridBot) continue;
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
                    .priority(5)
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
            prepareExplorerStateAndRegions(fbWidth, fbHeight);
            scheduleVisibleThumbnails(fbWidth, fbHeight);
            rebuildThumbGridMesh(fbWidth, fbHeight);
            rebuildStarOverlayMesh(fbWidth, fbHeight);
            rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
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
        if (slot.window == nullptr || engine == nullptr || slot.renderer == nullptr) {
            return false;
        }
        if (glfwGetWindowAttrib(slot.window, GLFW_ICONIFIED) == GLFW_TRUE) return false;

        int fbWidth = 0;
        int fbHeight = 0;
        windowHost.getClientSize(slot.index, fbWidth, fbHeight);
        if (fbWidth <= 0 || fbHeight <= 0) return false;

        // Proactively recreate the Vulkan SwapChain BEFORE rendering whenever the HWND size changed.
        // Without this, Filament renders the first frame at the new viewport into the old swapchain size
        // (shifting vertically by oldH - newH and stretching), then rebuilds on VK_SUBOPTIMAL_KHR
        // and visibly jumps on the following frame.
        const bool swapChainResized =
                (slot.swapChain == nullptr || fbWidth != slot.swapChainWidth || fbHeight != slot.swapChainHeight);
        if (swapChainResized) {
            if (slot.swapChain != nullptr) {
                engine->flushAndWait();
                engine->destroy(slot.swapChain);
                slot.swapChain = nullptr;
            }
            slot.swapChain = engine->createSwapChain(windowHost.nativeSwapChainHandle(slot.window));
            if (slot.swapChain == nullptr) return false;
            slot.swapChainWidth = fbWidth;
            slot.swapChainHeight = fbHeight;
        }

        if (fbWidth != slot.viewportWidth || fbHeight != slot.viewportHeight) {
            updateSlotLayout(slot, fbWidth, fbHeight);
            if (!thumbnailMode && (modalActive || hasActiveToast() || uiInScene)) {
                rebuildExplorerUiMesh(fbWidth, fbHeight);
            }
        } else {
            if (thumbnailMode && (thumbGridDirty || thumbQueueDirty || uiDirty)) {
                prepareExplorerStateAndRegions(fbWidth, fbHeight);
                if (thumbQueueDirty) scheduleVisibleThumbnails(fbWidth, fbHeight);
                if (thumbGridDirty) rebuildThumbGridMesh(fbWidth, fbHeight);
                if (uiDirty) rebuildExplorerUiMesh(fbWidth, fbHeight, /*alreadyPrepared=*/true);
            } else if (!thumbnailMode && (modalActive || hasActiveToast() || uiInScene) && uiDirty) {
                rebuildExplorerUiMesh(fbWidth, fbHeight);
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
        const bool mustPresent = waitForPresent || swapChainResized;
        const int maxAttempts = mustPresent ? 2 : 1;
        for (int attempt = 0; attempt < maxAttempts; attempt++) {
            if (slot.renderer->beginFrame(slot.swapChain)) {
                slot.renderer->render(slot.view);
                slot.renderer->endFrame();
                presented = true;
                break;
            }
            if (mustPresent) {
                engine->flushAndWait();
            }
        }
        if (!presented) {
            needsRender = true;
            return false;
        }
        needsRender = false;
        lastPresentedWidth = fbWidth;
        lastPresentedHeight = fbHeight;
        resizePendingPresent = false;

        bool flushed = false;
        if (mustPresent || (revealIfFirst && !shown)) {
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
        if (updateFolderIndex) {
            const std::filesystem::path nextDir = currentFilePath.parent_path();
            if (!nextDir.empty() && !pathsEqual(folderIndex.directory(), nextDir)) {
                applyFolderSettings(nextDir);
                applyBackgroundClearColors();
            }
        }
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
            showToast("Indexing Folder", "Please wait while files are scanned.", ModalTone::Warning);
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

    static bool filenameMatchesQuery(const std::filesystem::path& p, const std::string& lowerQuery) {
        if (lowerQuery.empty()) return true;
        std::string name = utf8FromPath(p.filename());
        for (char& ch : name) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        return name.find(lowerQuery) != std::string::npos;
    }

    static bool isAnimatedCandidateExtension(const std::filesystem::path& p) {
        std::string ext = p.extension().string();
        for (char& ch : ext) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }
        return ext == ".gif" || ext == ".webp";
    }

    void ensureOrientationsCachedForFolder() {
        if (shared == nullptr) return;
        const std::vector<std::filesystem::path> imgs = folderIndex.allFiles();
        for (const auto& p : imgs) {
            const std::string key = utf8FromPath(p);
            if (shared->aspectRatioCache.find(key) != shared->aspectRatioCache.end()) continue;
            int w = 0, h = 0, ch = 0;
            if (probeImageDimensions(p, w, h, ch) && w > 0 && h > 0) {
                shared->aspectRatioCache[key] = std::clamp(
                        static_cast<float>(w) / static_cast<float>(h), 0.45f, 2.8f);
            }
        }
    }

    void ensureColorMasksCachedForFolder() {
        if (shared == nullptr) return;
        const std::vector<std::filesystem::path> imgs = folderIndex.allFiles();
        int decodedBudget = 0;
        for (const auto& p : imgs) {
            const std::string key = utf8FromPath(p);
            if (shared->colorMaskCache.find(key) != shared->colorMaskCache.end()) continue;
            // Fast path: reuse already-generated thumbnail PNG from ~/.epsydo/thumbs/.
            const std::filesystem::path tp = ThumbCache::cachePathFor(p);
            std::error_code ec;
            if (std::filesystem::is_regular_file(tp, ec) && !ec) {
                LoadedImage timg = decodeImageFile(tp);
                if (timg.pixels != nullptr && timg.width > 0 && timg.height > 0) {
                    const uint16_t mask = computeDominantColorMask(timg.pixels, timg.width, timg.height);
                    if (mask != 0) shared->colorMaskCache[key] = mask;
                    continue;
                }
            }
            // Fallback for uncached small folders: decode up to 48 images on demand.
            if (decodedBudget < 48) {
                LoadedImage full = decodeImageFile(p);
                if (full.pixels != nullptr && full.width > 0 && full.height > 0) {
                    const uint16_t mask = computeDominantColorMask(full.pixels, full.width, full.height);
                    if (mask != 0) shared->colorMaskCache[key] = mask;
                }
                decodedBudget++;
            }
        }
    }

    void applyActiveFiltersAndRefresh(const bool resetScroll = true) {
        if (!thumbnailMode) return;
        const std::filesystem::path focusPath = activeContextPath();
        syncThumbFilesFromFolderIndex(
                focusPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(focusPath), 0);
        if (resetScroll) thumbScrollY = 0.0;
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        uiDirty = true;
        needsRender = true;
    }

    void clearAllFilters(const bool refresh = true) {
        const bool hadAny = !searchQuery.empty() || searchFocused || thumbFavoritesOnly ||
                thumbFilterType != ExplorerFilterType::All ||
                thumbFilterOrient != ExplorerOrientationFilter::Any ||
                thumbFilterColor != 0 ||
                similarReviewActive;
        searchQuery.clear();
        searchFocused = false;
        searchCaretPos = 0;
        thumbFavoritesOnly = false;
        thumbFilterType = ExplorerFilterType::All;
        thumbFilterOrient = ExplorerOrientationFilter::Any;
        thumbFilterColor = 0;
        similarReviewActive = false;
        similarGroupedPaths.clear();
        similarLowerResPaths.clear();
        similarGroupCount = 0;
        similarLowerResBytes = 0;
        if (hadAny && refresh && thumbnailMode) {
            applyActiveFiltersAndRefresh(true);
        }
    }

    void syncThumbFilesFromFolderIndex(
            const std::optional<std::filesystem::path>& focusPath = std::nullopt,
            const size_t fallbackIndex = 0) {
        stopVideoPreview();
        std::string lowerQuery = searchQuery;
        for (char& ch : lowerQuery) {
            if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
        }

        std::vector<std::filesystem::path> dirs;
        std::vector<std::filesystem::path> imgs;
        std::vector<std::filesystem::path> others;

        if (similarReviewActive) {
            std::error_code ec;
            for (const auto& p : similarGroupedPaths) {
                if (std::filesystem::exists(p, ec) && !ec && filenameMatchesQuery(p, lowerQuery)) {
                    imgs.push_back(p);
                }
                ec.clear();
            }
        } else {
            dirs = folderIndex.allDirectories();
            imgs = folderIndex.allFiles();
            others = folderIndex.allOtherFiles();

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
                    showToast("Favorites Cleared", "No favorites remain in this folder.", ModalTone::Warning);
                } else {
                    dirs.clear();
                    others.clear();
                    imgs = std::move(filtered);
                }
            }

            if (thumbFilterType == ExplorerFilterType::Images) {
                dirs.clear();
                others.clear();
            } else if (thumbFilterType == ExplorerFilterType::Videos) {
                dirs.clear();
                imgs.clear();
                std::vector<std::filesystem::path> vids;
                for (auto& o : others) {
                    if (isSupportedVideoExtension(o)) vids.push_back(std::move(o));
                }
                others = std::move(vids);
            } else if (thumbFilterType == ExplorerFilterType::Animated) {
                dirs.clear();
                others.clear();
                std::vector<std::filesystem::path> anims;
                for (auto& f : imgs) {
                    if (isAnimatedCandidateExtension(f)) anims.push_back(std::move(f));
                }
                imgs = std::move(anims);
            } else if (thumbFilterType == ExplorerFilterType::Folders) {
                imgs.clear();
                others.clear();
            }

            if (thumbFilterOrient != ExplorerOrientationFilter::Any && shared != nullptr) {
                dirs.clear();
                others.clear();
                std::vector<std::filesystem::path> shaped;
                for (auto& f : imgs) {
                    const auto it = shared->aspectRatioCache.find(utf8FromPath(f));
                    if (it == shared->aspectRatioCache.end()) continue;
                    const float ar = it->second;
                    const bool match =
                            (thumbFilterOrient == ExplorerOrientationFilter::Landscape && ar > 1.08f) ||
                            (thumbFilterOrient == ExplorerOrientationFilter::Portrait && ar < 0.92f) ||
                            (thumbFilterOrient == ExplorerOrientationFilter::Square && ar >= 0.92f && ar <= 1.08f);
                    if (match) shaped.push_back(std::move(f));
                }
                imgs = std::move(shaped);
            }

            if (thumbFilterColor >= 1 && thumbFilterColor <= 9 && shared != nullptr) {
                dirs.clear();
                const uint16_t wantBit = static_cast<uint16_t>(1u << (thumbFilterColor - 1));
                std::vector<std::filesystem::path> coloredImgs;
                for (auto& f : imgs) {
                    const auto it = shared->colorMaskCache.find(utf8FromPath(f));
                    if (it != shared->colorMaskCache.end() && (it->second & wantBit) != 0) {
                        coloredImgs.push_back(std::move(f));
                    }
                }
                imgs = std::move(coloredImgs);
                std::vector<std::filesystem::path> coloredOthers;
                for (auto& o : others) {
                    const auto it = shared->colorMaskCache.find(utf8FromPath(o));
                    if (it != shared->colorMaskCache.end() && (it->second & wantBit) != 0) {
                        coloredOthers.push_back(std::move(o));
                    }
                }
                others = std::move(coloredOthers);
            }

            if (!lowerQuery.empty()) {
                auto filterByName = [&](std::vector<std::filesystem::path>& vec) {
                    std::vector<std::filesystem::path> out;
                    out.reserve(vec.size());
                    for (auto& p : vec) {
                        if (filenameMatchesQuery(p, lowerQuery)) out.push_back(std::move(p));
                    }
                    vec = std::move(out);
                };
                filterByName(dirs);
                filterByName(imgs);
                filterByName(others);
            }
        }
        const size_t newDirCount = dirs.size();

        std::vector<std::filesystem::path> combined;
        combined.reserve(dirs.size() + imgs.size() + others.size());
        for (auto& d : dirs) combined.push_back(std::move(d));
        for (auto& f : imgs) combined.push_back(std::move(f));
        for (auto& o : others) combined.push_back(std::move(o));

        if (combined != thumbFiles || newDirCount != thumbDirCount) {
            // Keep all 1022 GPU thumbnail slots warm across tabs & folder navigation (path-keyed LRU)
            // so switching back and forth between tabs or Back/Forward is 0ms with zero redraw.
            std::unordered_map<std::string, uint32_t> pathToSlot;
            pathToSlot.reserve(256);
            for (uint32_t i = 0; i < THUMB_DYNAMIC_SLOTS; i++) {
                if (thumbGpuSlots[i].occupied && !thumbGpuSlots[i].pathKey.empty()) {
                    pathToSlot[thumbGpuSlots[i].pathKey] = i;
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
            thumbFilenamesUtf8.clear();
            thumbDirCount = newDirCount;
            thumbFileToSlot.clear();
            thumbFailedIndices.clear();

            for (size_t newIdx = 0; newIdx < thumbFiles.size(); newIdx++) {
                const std::string key = utf8FromPath(thumbFiles[newIdx]);
                if (const auto it = pathToSlot.find(key); it != pathToSlot.end()) {
                    const uint32_t slotIdx = it->second;
                    thumbGpuSlots[slotIdx].folderGeneration = thumbFolderGen;
                    thumbGpuSlots[slotIdx].fileIndex = newIdx;
                    thumbGpuSlots[slotIdx].lastUsedTick = ++thumbLruTick;
                    thumbFileToSlot[newIdx] = slotIdx;
                }
                if (failedPaths.find(key) != failedPaths.end()) {
                    thumbFailedIndices.insert(newIdx);
                }
            }
            thumbCache.setFolder(thumbFolderGen, thumbFiles);
            populateThumbAspectRatios(/*probeUncachedImages=*/thumbGalleryMode);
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
        log(std::string("Sort order: ") + (order == FolderSortOrder::LastModified ? "Last Modified" : "Name"));
    }

    void deleteCurrentImage() {
        if (transferInProgress || showingEmptyMessage) return;
        const std::filesystem::path target = activeContextPath();
        if (target.empty()) return;

        std::error_code dirEc;
        const bool isDir = std::filesystem::is_directory(target, dirEc) && !dirEc;
        const std::string itemName = utf8FromPath(target.filename());

        const bool confirmed = showConfirmModal(
                ModalTone::Danger,
                isDir ? "Delete Folder?" : "Delete File?",
                "Are you sure you want to send \"" + itemName + "\" to the Recycle Bin?",
                "Delete",
                "Cancel");
        if (!confirmed) return;

        const size_t prevThumbIdx = thumbSelected;
        if (thumbnailMode && !isDir && thumbSelected < thumbFiles.size()) {
            selectFolderIndexByPath(thumbFiles[thumbSelected]);
        }

        std::string err;
        if (!platform::recycleFileToTrash(activeWindow(), target, err)) {
            log(err);
            showToast("Delete Failed", "Could not delete " + itemName, ModalTone::Danger, 3000);
            return;
        }

        if (!isDir) {
            favorites.remove(target);
        }
        if (!isDir && FolderIndex::isSupportedImageExtension(target)) {
            folderIndex.removeFile(target);
        } else {
            folderIndex.refresh(std::nullopt);
        }
        folderWatcher.clearPending();
        log("Deleted to Recycle Bin: " + utf8FromPath(target));

        if (thumbnailMode) {
            syncThumbFilesFromFolderIndex(std::nullopt, prevThumbIdx);
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            uiDirty = true;
            needsRender = true;
            showToast("Deleted", itemName + " moved to Recycle Bin", ModalTone::Danger);
            return;
        }

        const size_t remainingImgs = folderIndex.imageCount();
        if (remainingImgs == 0) {
            showEmptyFolderMessage();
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

        // If the currently viewed folder itself was deleted/moved externally while in Explorer View,
        // step cleanly up to the nearest existing parent directory instead of stranding the window.
        if (thumbnailMode) {
            std::error_code dirEc;
            if (!std::filesystem::is_directory(watchedDir, dirEc) || dirEc) {
                std::filesystem::path fallback = watchedDir.parent_path();
                while (!fallback.empty()) {
                    std::error_code pEc;
                    if (std::filesystem::is_directory(fallback, pEc) && !pEc) break;
                    const std::filesystem::path nextParent = fallback.parent_path();
                    if (nextParent == fallback) {
                        fallback.clear();
                        break;
                    }
                    fallback = nextParent;
                }
                if (fallback.empty()) fallback = platform::userHomeDir();
                log("Watched folder removed externally (" + utf8FromPath(watchedDir)
                        + "); navigating up to " + utf8FromPath(fallback));
                navigateThumbnailDirectory(fallback, std::nullopt, /*recordHistory=*/false);
                return;
            }
        }

        const std::filesystem::path prevItemPath = activeContextPath();
        const std::filesystem::path prevImgFocus = activeContextFilePath();
        const std::optional<std::filesystem::path> focus =
                prevImgFocus.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevImgFocus);
        folderIndex.refresh(focus);
        const std::vector<std::filesystem::path> latestDirs = folderIndex.allDirectories();
        const std::vector<std::filesystem::path> latest = folderIndex.allFiles();
        const std::vector<std::filesystem::path> latestOther = folderIndex.allOtherFiles();
        favorites.reloadIfChanged();
        log("External folder change in " + utf8FromPath(watchedDir)
                + " (images=" + std::to_string(latest.size())
                + ", dirs=" + std::to_string(latestDirs.size())
                + ", other=" + std::to_string(latestOther.size()) + ")");

        // In Explorer / Thumbnail View, always stay inside Explorer View even when a folder becomes empty.
        if (thumbnailMode) {
            const std::optional<std::filesystem::path> thumbFocus =
                    prevItemPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(prevItemPath);
            syncThumbFilesFromFolderIndex(thumbFocus, thumbSelected);
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            uiDirty = true;
            needsRender = true;
            return;
        }

        if (latest.empty()) {
            if (!showingEmptyMessage) {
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
            if (!latestDirs.empty() || !latestOther.empty()) {
                navigateThumbnailDirectory(watchedDir);
            }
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
        showToast(isNowFav ? "Added to Favorites" : "Removed from Favorites",
                utf8FromPath(target.filename()),
                isNowFav ? ModalTone::Positive : ModalTone::Warning);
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
        thumbFilenamesUtf8.clear();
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
    void checkForSimilarImages();
    void recycleSimilarLowerRes();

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
            try {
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
            } catch (const std::exception& e) {
                logError(std::string("MoveFavorites worker exception: ") + e.what());
            } catch (...) {
                logError("MoveFavorites worker unknown exception");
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
        if (thumbnailMode) {
            syncThumbFilesFromFolderIndex(std::nullopt, thumbDirCount + folderIndex.currentIndex());
            ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
            thumbQueueDirty = true;
            thumbGridDirty = true;
            starDirty = true;
            uiDirty = true;
            needsRender = true;
        } else if (remainingCount == 0) {
            showEmptyFolderMessage();
        } else {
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

    WindowRect currentWindowRect() const {
        WindowRect r{};
        if (activeWindow() == nullptr) return r;
        glfwGetWindowPos(activeWindow(), &r.x, &r.y);
        windowHost.getClientSize(activeSlot, r.width, r.height);
        return r;
    }

    void navigateThumbnailDirectory(
            const std::filesystem::path& dirPath,
            const std::optional<std::filesystem::path>& focusChildPath = std::nullopt,
            const bool recordHistory = true,
            const std::optional<double> restoreScrollY = std::nullopt,
            const int maxPreloadMs = 380) {
        if (activeWindow() == nullptr) return;
        const std::filesystem::path cleanDir = resolveFullPath(stripTrailingSeparators(dirPath));
        std::error_code ec;
        if (!std::filesystem::is_directory(cleanDir, ec) || ec) return;

        const std::filesystem::path prevDir = activeFolderPath();
        if (recordHistory && !prevDir.empty() && !pathsEqual(prevDir, cleanDir) && !explorerTabs.empty()) {
            ExplorerTab& tab = explorerTabs[activeTabIndex];
            tab.backHistory.push_back(prevDir);
            tab.forwardHistory.clear();
        }

        stopSlideshow(false);
        clearAllFilters(/*refresh=*/false);
        closeDropdown();
        applyFolderSettings(cleanDir);
        folderIndex.setDirectory(cleanDir);
        folderWatcher.watch(cleanDir);

        ensureThumbResourcesInitialized();
        ensureUiResourcesInitialized();
        const bool wasAlreadyThumb = thumbnailMode;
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
        syncActiveTabState(cleanDir);

        const WindowRect targetRect = (wasAlreadyThumb && explorerChromeVisible)
                ? currentWindowRect()
                : (hasExplorerSavedRect
                        ? explorerSavedRect
                        : (explorerChromeVisible
                                ? defaultExplorerWindowRect(monitor)
                                : centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout)));
        prepareExplorerStateAndRegions(targetRect.width, targetRect.height);
        if (restoreScrollY.has_value()) {
            const ThumbGridMetrics gm = computeThumbMetrics(targetRect.width, targetRect.height);
            thumbScrollY = std::clamp(*restoreScrollY, 0.0, gm.maxScrollY);
        } else {
            thumbScrollY = 0.0;
            ensureSelectedThumbVisible(targetRect.width, targetRect.height);
        }
        // Decode & upload the visible page of icons/thumbnails behind the scenes while the
        // previous folder stays undisturbed on screen, then present atomically in a single VSync!
        if (maxPreloadMs > 0) {
            preloadVisibleThumbsBeforePresent(targetRect.width, targetRect.height, maxPreloadMs);
        } else {
            scheduleVisibleThumbnails(targetRect.width, targetRect.height);
        }
        setSceneMode(true);
        if (shown && windowHost.matchesWindowRect(activeSlot, targetRect) && !windowHost.hasClipRegion(activeSlot)) {
            // Same window rect: render in-place on the active Vulkan swapchain (zero HWND hide/show DWM flash!).
            updateSlotLayout(active(), targetRect.width, targetRect.height);
            renderSlot(active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
        } else {
            swapToStandby(targetRect, std::nullopt);
        }
        updateWindowTitle(cleanDir);
        log("Opened Explorer directory: " + utf8FromPath(activeFolderPath())
                + " (items=" + std::to_string(thumbFiles.size())
                + ", dirs=" + std::to_string(thumbDirCount) + ")");
    }

    void navigateBackInTab() {
        if (!thumbnailMode || explorerTabs.empty()) {
            navigateToParentFolder();
            return;
        }
        ExplorerTab& tab = explorerTabs[activeTabIndex];
        if (!tab.backHistory.empty()) {
            const std::filesystem::path curDir = activeFolderPath();
            const std::filesystem::path target = tab.backHistory.back();
            tab.backHistory.pop_back();
            if (!curDir.empty()) tab.forwardHistory.push_back(curDir);
            navigateThumbnailDirectory(target, std::nullopt, /*recordHistory=*/false);
        } else {
            navigateToParentFolder();
        }
    }

    void navigateForwardInTab() {
        if (!thumbnailMode || explorerTabs.empty()) return;
        ExplorerTab& tab = explorerTabs[activeTabIndex];
        if (tab.forwardHistory.empty()) return;
        const std::filesystem::path curDir = activeFolderPath();
        const std::filesystem::path target = tab.forwardHistory.back();
        tab.forwardHistory.pop_back();
        if (!curDir.empty()) tab.backHistory.push_back(curDir);
        navigateThumbnailDirectory(target, std::nullopt, /*recordHistory=*/false);
    }

    void openNewExplorerTab(const std::filesystem::path& dirPath) {
        if (!thumbnailMode) return;
        std::filesystem::path target = dirPath.empty() ? platform::userHomeDir() : dirPath;
        std::error_code ec;
        if (!std::filesystem::is_directory(target, ec) || ec) {
            target = activeFolderPath();
        }
        if (target.empty()) return;
        syncActiveTabState(activeFolderPath());
        ExplorerTab tab;
        tab.directory = resolveFullPath(stripTrailingSeparators(target));
        explorerTabs.push_back(std::move(tab));
        activeTabIndex = explorerTabs.size() - 1;
        navigateThumbnailDirectory(explorerTabs[activeTabIndex].directory, std::nullopt, false);
    }

    void switchExplorerTab(const size_t idx) {
        if (!thumbnailMode || idx >= explorerTabs.size() || idx == activeTabIndex) return;
        syncActiveTabState(activeFolderPath());
        activeTabIndex = idx;
        const ExplorerTab& tab = explorerTabs[activeTabIndex];
        const std::optional<std::filesystem::path> focus = tab.selectedPath.empty()
                ? std::nullopt
                : std::optional<std::filesystem::path>(tab.selectedPath);
        navigateThumbnailDirectory(tab.directory, focus, false, tab.scrollY, /*maxPreloadMs=*/450);
    }

    void closeExplorerTab(const size_t idx, const int maxPreloadMs = 380) {
        if (!thumbnailMode || idx >= explorerTabs.size()) return;
        if (explorerTabs.size() <= 1) {
            closeRequested = true;
            return;
        }
        const bool closingActive = (idx == activeTabIndex);
        explorerTabs.erase(explorerTabs.begin() + static_cast<std::ptrdiff_t>(idx));
        if (activeTabIndex >= explorerTabs.size()) {
            activeTabIndex = explorerTabs.size() - 1;
        } else if (idx < activeTabIndex) {
            activeTabIndex--;
        }
        if (closingActive) {
            const ExplorerTab& tab = explorerTabs[activeTabIndex];
            const std::optional<std::filesystem::path> focus = tab.selectedPath.empty()
                    ? std::nullopt
                    : std::optional<std::filesystem::path>(tab.selectedPath);
            navigateThumbnailDirectory(tab.directory, focus, false, tab.scrollY, maxPreloadMs);
        } else {
            uiDirty = true;
            needsRender = true;
        }
    }

    void cancelTabDrag() {
        if (!tabDragging) return;
        tabDragging = false;
        tabDragOffsetX = 0.0f;
        windowHost.setMouseCapture(activeSlot, false);
        uiDirty = true;
        needsRender = true;
    }

    void detachTabToNewWindow(const size_t idx, const float clientDropX, const float clientDropY) {
        if (!thumbnailMode || shared == nullptr || idx >= explorerTabs.size() || explorerTabs.size() <= 1) return;
        syncActiveTabState(activeFolderPath());
        const ExplorerTab& tab = explorerTabs[idx];
        if (tab.directory.empty()) return;

        int screenX = 0;
        int screenY = 0;
        if (!platform::cursorScreenPos(screenX, screenY)) {
            if (!windowHost.clientToScreen(activeSlot,
                    static_cast<int>(std::lround(clientDropX)),
                    static_cast<int>(std::lround(clientDropY)),
                    screenX, screenY)) {
                const WindowRect cur = currentWindowRect();
                screenX = cur.x + 48;
                screenY = cur.y + 48;
            }
        }

        const WindowRect cur = currentWindowRect();
        const platform::Rect work = platform::monitorWorkAreaAtPoint(screenX, screenY);
        const int w = std::clamp(cur.width, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.width));
        const int h = std::clamp(cur.height, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.height));
        const int grabX = std::clamp(static_cast<int>(std::lround(tabDragGrabOffsetX)), 16, 180);
        const int grabY = 20;

        PendingTearOff req;
        req.source = this;
        req.tabIndex = idx;
        req.tab = tab;
        req.rect = {screenX - grabX, screenY - grabY, w, h};
        req.grabX = grabX;
        req.grabY = grabY;
        req.thumbCellSize = thumbLayout.cellSize;
        req.navPaneWidthDip = navPaneWidthDip;
        req.chromeVisible = explorerChromeVisible;
        req.captionsVisible = thumbCaptionsVisible;
        req.galleryMode = thumbGalleryMode;
        req.sortOrder = folderIndex.sortOrder();
        shared->pendingTearOff = std::move(req);
    }

    void toggleExplorerChrome() {
        if (!thumbnailMode) return;
        explorerChromeVisible = !explorerChromeVisible;
        saveSettings();
        const int fbW = active().viewportWidth;
        const int fbH = active().viewportHeight;
        prepareExplorerStateAndRegions(fbW, fbH);
        ensureSelectedThumbVisible(fbW, fbH);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        uiDirty = true;
        needsRender = true;
        if (!explorerChromeVisible) {
            showToast("Minimal Mode", "Press N to restore navigation", ModalTone::Info);
        }
    }

    void toggleThumbCaptions() {
        if (!thumbnailMode) return;
        thumbCaptionsVisible = !thumbCaptionsVisible;
        saveSettings();
        thumbGridDirty = true;
        uiDirty = true;
        needsRender = true;
    }

    void setThumbGalleryMode(const bool enabled) {
        if (!thumbnailMode || thumbGalleryMode == enabled) return;
        thumbGalleryMode = enabled;
        cachedGalleryValid = false;
        if (thumbGalleryMode) {
            populateThumbAspectRatios(/*probeUncachedImages=*/true);
        }
        saveSettings();
        const int fbW = active().viewportWidth;
        const int fbH = active().viewportHeight;
        prepareExplorerStateAndRegions(fbW, fbH);
        ensureSelectedThumbVisible(fbW, fbH);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        uiDirty = true;
        needsRender = true;
    }

    void setThumbCellSizePreset(const int px) {
        if (!thumbnailMode) return;
        const int clamped = std::clamp(px, 96, 512);
        if (thumbLayout.cellSize == clamped) return;
        thumbLayout.cellSize = clamped;
        cachedGalleryValid = false;
        saveSettings();
        ensureSelectedThumbVisible(active().viewportWidth, active().viewportHeight);
        thumbQueueDirty = true;
        thumbGridDirty = true;
        starDirty = true;
        uiDirty = true;
        needsRender = true;
    }

    void closeDropdown() {
        if (openDropdown == ExplorerDropdownKind::None) return;
        openDropdown = ExplorerDropdownKind::None;
        explorerState.openDropdown = ExplorerDropdownKind::None;
        uiDirty = true;
        needsRender = true;
    }

    void setOpenDropdown(const ExplorerDropdownKind kind) {
        if (openDropdown == kind) return;
        if (kind != ExplorerDropdownKind::None) {
            stopVideoPreview();
        }
        openDropdown = kind;
        explorerState.openDropdown = kind;
        uiDirty = true;
        needsRender = true;
    }

    void handleExplorerDropdownAction(const ExplorerMenuAction act) {
        closeDropdown();
        switch (act) {
            case ExplorerMenuAction::SortLastModified:
                applySortOrder(FolderSortOrder::LastModified);
                break;
            case ExplorerMenuAction::SortName:
                applySortOrder(FolderSortOrder::Name);
                break;
            case ExplorerMenuAction::ViewGridUniform:
                setThumbGalleryMode(false);
                break;
            case ExplorerMenuAction::ViewGalleryJustified:
                setThumbGalleryMode(true);
                break;
            case ExplorerMenuAction::SizeExtraLarge:
                setThumbCellSizePreset(320);
                break;
            case ExplorerMenuAction::SizeLarge:
                setThumbCellSizePreset(256);
                break;
            case ExplorerMenuAction::SizeMedium:
                setThumbCellSizePreset(216);
                break;
            case ExplorerMenuAction::SizeSmall:
                setThumbCellSizePreset(144);
                break;
            case ExplorerMenuAction::SizeCompact:
                setThumbCellSizePreset(112);
                break;
            case ExplorerMenuAction::ToggleFilenames:
                toggleCaptionsRequested = true;
                break;
            case ExplorerMenuAction::ToggleFavoritesOnly:
                toggleFavoritesFilterRequested = true;
                break;
            case ExplorerMenuAction::ToggleMinimalMode:
                toggleExplorerChromeRequested = true;
                break;
            case ExplorerMenuAction::FilterTypeAll:
                thumbFilterType = ExplorerFilterType::All;
                similarReviewActive = false;
                applyActiveFiltersAndRefresh(true);
                break;
            case ExplorerMenuAction::FilterTypeImages:
                thumbFilterType = ExplorerFilterType::Images;
                similarReviewActive = false;
                applyActiveFiltersAndRefresh(true);
                break;
            case ExplorerMenuAction::FilterTypeVideos:
                thumbFilterType = ExplorerFilterType::Videos;
                similarReviewActive = false;
                applyActiveFiltersAndRefresh(true);
                break;
            case ExplorerMenuAction::FilterTypeAnimated:
                thumbFilterType = ExplorerFilterType::Animated;
                similarReviewActive = false;
                applyActiveFiltersAndRefresh(true);
                break;
            case ExplorerMenuAction::FilterTypeFolders:
                thumbFilterType = ExplorerFilterType::Folders;
                similarReviewActive = false;
                applyActiveFiltersAndRefresh(true);
                break;
            case ExplorerMenuAction::FilterOrientAny:
                thumbFilterOrient = ExplorerOrientationFilter::Any;
                similarReviewActive = false;
                applyActiveFiltersAndRefresh(true);
                break;
            case ExplorerMenuAction::FilterOrientLandscape:
                thumbFilterOrient = ExplorerOrientationFilter::Landscape;
                similarReviewActive = false;
                ensureOrientationsCachedForFolder();
                applyActiveFiltersAndRefresh(true);
                break;
            case ExplorerMenuAction::FilterOrientPortrait:
                thumbFilterOrient = ExplorerOrientationFilter::Portrait;
                similarReviewActive = false;
                ensureOrientationsCachedForFolder();
                applyActiveFiltersAndRefresh(true);
                break;
            case ExplorerMenuAction::FilterOrientSquare:
                thumbFilterOrient = ExplorerOrientationFilter::Square;
                similarReviewActive = false;
                ensureOrientationsCachedForFolder();
                applyActiveFiltersAndRefresh(true);
                break;
            case ExplorerMenuAction::FilterClearAll:
                clearAllFilters(true);
                break;
            case ExplorerMenuAction::ToolFindSimilar:
                checkForSimilarImages();
                break;
            case ExplorerMenuAction::ToolRecycleSimilarLowerRes:
                recycleSimilarLowerRes();
                break;
            case ExplorerMenuAction::ToolExactDuplicates:
                checkForDuplicates();
                break;
            case ExplorerMenuAction::ToolMoveFavorites:
                moveFavoritesRequested = true;
                break;
            default:
                break;
        }
    }

    void toggleExplorerMaximize() {
        if (!thumbnailMode || activeWindow() == nullptr) return;
        if (explorerMaximized) {
            explorerMaximized = false;
            applyExplorerRoundedCorners();
            const WindowRect target = (explorerRestoreRect.width >= 200 && explorerRestoreRect.height >= 200)
                    ? explorerRestoreRect
                    : defaultExplorerWindowRect(monitorForWindow(activeWindow()));
            swapToStandby(target, std::nullopt);
        } else {
            explorerRestoreRect = currentWindowRect();
            explorerMaximized = true;
            applyExplorerRoundedCorners();
            const platform::Rect work = windowHost.monitorWorkAreaForSlot(activeSlot);
            const WindowRect target{work.x, work.y, work.width, work.height};
            swapToStandby(target, std::nullopt);
        }
        uiDirty = true;
        thumbGridDirty = true;
        needsRender = true;
    }

    void refreshSystemTheme() {
        explorerTheme = ExplorerTheme::fromWindowsSystem();
        applyBackgroundClearColors();
        thumbGridDirty = true;
        uiDirty = true;
        needsRender = true;
    }

    void handleExplorerAction(const ExplorerHitResult& hit, const bool middleClick) {
        switch (hit.action) {
            case ExplorerActionId::CaptionMinimize:
                windowHost.minimizeWindow();
                break;
            case ExplorerActionId::CaptionMaximize:
                toggleExplorerMaximize();
                break;
            case ExplorerActionId::CaptionClose:
                closeRequested = true;
                break;
            case ExplorerActionId::TabSelect:
                if (hit.index >= 0) {
                    if (middleClick) closeExplorerTab(static_cast<size_t>(hit.index));
                    else switchExplorerTab(static_cast<size_t>(hit.index));
                }
                break;
            case ExplorerActionId::TabClose:
                if (hit.index >= 0) closeExplorerTab(static_cast<size_t>(hit.index));
                break;
            case ExplorerActionId::TabNew:
                openNewExplorerTab(platform::userHomeDir());
                break;
            case ExplorerActionId::NavBack:
                navigateBackInTab();
                break;
            case ExplorerActionId::NavForward:
                navigateForwardInTab();
                break;
            case ExplorerActionId::NavUp:
                navigateToParentFolder();
                break;
            case ExplorerActionId::NavRefresh:
                if (!activeFolderPath().empty()) {
                    // Invalidate cached GPU slots for the current folder so manual Refresh reloads changed files.
                    for (const auto& [idx, slotIdx] : thumbFileToSlot) {
                        thumbGpuSlots[slotIdx].occupied = false;
                        thumbGpuSlots[slotIdx].pathKey.clear();
                    }
                    thumbFileToSlot.clear();
                    thumbFailedIndices.clear();
                    navigateThumbnailDirectory(activeFolderPath(), std::nullopt, false);
                    showToast("Refreshed", "Folder contents reloaded", ModalTone::Positive);
                }
                break;
            case ExplorerActionId::BreadcrumbClick:
                if (hit.index >= 0 && static_cast<size_t>(hit.index) < explorerState.breadcrumbs.size()) {
                    const std::filesystem::path& target = explorerState.breadcrumbs[static_cast<size_t>(hit.index)].targetPath;
                    if (middleClick) openNewExplorerTab(target);
                    else navigateThumbnailDirectory(target, std::nullopt, true);
                }
                break;
            case ExplorerActionId::CmdNewFolder: {
                const std::filesystem::path dir = activeFolderPath();
                if (!dir.empty()) {
                    if (const auto created = platform::createNewSubfolder(dir)) {
                        navigateThumbnailDirectory(dir, *created, false);
                        showToast("Folder Created", utf8FromPath(created->filename()), ModalTone::Positive);
                    } else {
                        showToast("Create Folder Failed", "Could not create a new subfolder here.", ModalTone::Danger, 2800);
                    }
                }
                break;
            }
            case ExplorerActionId::CmdRename:
                renameRequested = true;
                break;
            case ExplorerActionId::CmdDelete:
                closeDropdown();
                deleteRequested = true;
                break;
            case ExplorerActionId::CmdSortMenu:
                setOpenDropdown(openDropdown == ExplorerDropdownKind::Sort
                        ? ExplorerDropdownKind::None : ExplorerDropdownKind::Sort);
                break;
            case ExplorerActionId::CmdViewMenu:
                setOpenDropdown(openDropdown == ExplorerDropdownKind::View
                        ? ExplorerDropdownKind::None : ExplorerDropdownKind::View);
                break;
            case ExplorerActionId::CmdFilterMenu:
                setOpenDropdown(openDropdown == ExplorerDropdownKind::Filter
                        ? ExplorerDropdownKind::None : ExplorerDropdownKind::Filter);
                break;
            case ExplorerActionId::CmdToolsMenu:
                setOpenDropdown(openDropdown == ExplorerDropdownKind::Tools
                        ? ExplorerDropdownKind::None : ExplorerDropdownKind::Tools);
                break;
            case ExplorerActionId::DropdownColorSwatch:
                if (hit.index >= 0 && hit.index <= 9) {
                    const int nextCol = (hit.index == thumbFilterColor) ? 0 : hit.index;
                    thumbFilterColor = nextCol;
                    similarReviewActive = false;
                    closeDropdown();
                    if (thumbFilterColor != 0) {
                        ensureColorMasksCachedForFolder();
                    }
                    applyActiveFiltersAndRefresh(true);
                }
                break;
            case ExplorerActionId::DropdownItem:
                if (hit.index >= 0 && static_cast<size_t>(hit.index) < explorerRegions.dropdownItems.size()) {
                    const auto& item = explorerRegions.dropdownItems[static_cast<size_t>(hit.index)];
                    if (!item.isSeparator && item.enabled) {
                        handleExplorerDropdownAction(item.menuAction);
                    }
                }
                break;
            case ExplorerActionId::DropdownDismiss:
                closeDropdown();
                break;
            case ExplorerActionId::DropdownBackdrop:
                break;
            case ExplorerActionId::CmdToggleSort:
                cycleSortRequested = true;
                break;
            case ExplorerActionId::CmdThumbSmaller:
                pendingThumbSizeDelta -= 24;
                break;
            case ExplorerActionId::CmdThumbLarger:
                pendingThumbSizeDelta += 24;
                break;
            case ExplorerActionId::CmdToggleCaptions:
                toggleCaptionsRequested = true;
                break;
            case ExplorerActionId::CmdToggleFavorites:
                toggleFavoritesFilterRequested = true;
                break;
            case ExplorerActionId::CmdCheckDuplicates:
                checkForDuplicates();
                break;
            case ExplorerActionId::CmdToggleChrome:
                toggleExplorerChromeRequested = true;
                break;
            case ExplorerActionId::NavTreeToggleExpand:
            case ExplorerActionId::NavTreeActivate: {
                NavTreeItem* item = findNavTreeItem(navRoots, hit.nodeId);
                if (item == nullptr) break;
                const bool wantToggle = (hit.action == ExplorerActionId::NavTreeToggleExpand) ||
                        (item->node.isVirtualLink && item->node.hasChildren);
                if (wantToggle) {
                    if (!item->childrenLoaded) {
                        std::vector<platform::NavNode> kids = platform::loadChildNavNodes(item->node);
                        item->childrenLoaded = true;
                        item->children.clear();
                        item->children.reserve(kids.size());
                        for (platform::NavNode& k : kids) {
                            NavTreeItem child;
                            child.node = std::move(k);
                            child.depth = item->depth + 1;
                            getOrLoadNavIconLayer(child.node);
                            item->children.push_back(std::move(child));
                        }
                        if (item->children.empty()) {
                            item->node.hasChildren = false;
                            navRowsCacheDirty = true;
                        }
                    }
                    if (!item->children.empty()) {
                        item->expanded = !item->expanded;
                        navRowsCacheDirty = true;
                    } else if (item->node.isVirtualLink) {
                        platform::activateVirtualNavNode(item->node);
                    }
                    uiDirty = true;
                    needsRender = true;
                } else if (!item->node.fsPath.empty()) {
                    if (middleClick) openNewExplorerTab(item->node.fsPath);
                    else navigateThumbnailDirectory(item->node.fsPath, std::nullopt, true);
                } else if (item->node.isVirtualLink) {
                    platform::activateVirtualNavNode(item->node);
                }
                break;
            }
            default:
                break;
        }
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
        navigateThumbnailDirectory(parent, curDir, true);
    }

    void enterThumbnailMode() {
        if (thumbnailMode || showingEmptyMessage || activeWindow() == nullptr) return;
        if (!folderIndex.isReady()) {
            showToast("Indexing Folder", "Please wait while files are scanned.", ModalTone::Warning);
            return;
        }
        stopSlideshow(false);
        ensureThumbResourcesInitialized();
        ensureUiResourcesInitialized();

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

        const WindowRect targetRect = hasExplorerSavedRect
                ? explorerSavedRect
                : (explorerChromeVisible
                        ? defaultExplorerWindowRect(monitor)
                        : centeredThumbWindowRect(thumbFiles.size(), monitor, thumbLayout));
        prepareExplorerStateAndRegions(targetRect.width, targetRect.height);
        thumbScrollY = 0.0;
        ensureSelectedThumbVisible(targetRect.width, targetRect.height);
        preloadVisibleThumbsBeforePresent(targetRect.width, targetRect.height, 380);
        setSceneMode(true);
        swapToStandby(targetRect, std::nullopt);
        log("Entered Explorer/Thumbnail mode: " + utf8FromPath(activeFolderPath())
                + " (items=" + std::to_string(thumbFiles.size())
                + ", dirs=" + std::to_string(thumbDirCount) + ")");
    }

    void exitThumbnailModeAndOpenSelected(const bool toggledByKey = false) {
        if (!thumbnailMode) return;
        stopVideoPreview();
        if (thumbSelected < thumbFiles.size() && isThumbDirectory(thumbSelected)) {
            if (!toggledByKey || !hasLoadedImage) {
                navigateThumbnailDirectory(thumbFiles[thumbSelected], std::nullopt, true);
                return;
            }
            // Pressed T while hovering a folder tile -> return to previously open image cleanly.
            if (!explorerMaximized) {
                explorerSavedRect = currentWindowRect();
                hasExplorerSavedRect = (explorerSavedRect.width >= 200 && explorerSavedRect.height >= 200);
            }
            thumbCache.clearPending();
            thumbnailMode = false;
            setSceneMode(false);
            applyBackgroundClearColors();
            const MonitorBounds monitor = monitorForWindow(activeWindow());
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
        // Non-image files open in their default Windows application when activated directly.
        if (!toggledByKey && thumbSelected >= thumbDirCount && thumbSelected < thumbFiles.size() &&
            !FolderIndex::isSupportedImageExtension(thumbFiles[thumbSelected])) {
            const std::filesystem::path chosen = thumbFiles[thumbSelected];
            stopVideoPreview();
            if (!platform::openFileWithDefaultApp(chosen)) {
                showToast("Open Failed", "Could not open " + utf8FromPath(chosen.filename()), ModalTone::Danger, 2800);
            }
            return;
        }
        // Double-clicking (or pressing Enter on) an image opens it in its own borderless Image View
        // window while keeping the Explorer folder view open underneath!
        if (!toggledByKey && shared != nullptr &&
            thumbSelected >= thumbDirCount && thumbSelected < thumbFiles.size() &&
            FolderIndex::isSupportedImageExtension(thumbFiles[thumbSelected])) {
            PendingOpenImage req;
            req.source = this;
            req.imagePath = thumbFiles[thumbSelected];
            req.monitor = (activeWindow() != nullptr) ? monitorForWindow(activeWindow()) : fullscreenMonitor;
            req.sortOrder = folderIndex.sortOrder();
            req.thumbCellSize = thumbLayout.cellSize;
            req.navPaneWidthDip = navPaneWidthDip;
            req.chromeVisible = explorerChromeVisible;
            req.captionsVisible = thumbCaptionsVisible;
            req.galleryMode = thumbGalleryMode;
            shared->pendingOpenImage = std::move(req);
            return;
        }
        if (!explorerMaximized) {
            explorerSavedRect = currentWindowRect();
            hasExplorerSavedRect = (explorerSavedRect.width >= 200 && explorerSavedRect.height >= 200);
        }
        if (blackBackground) {
            fullscreenMonitor = monitorForWindow(activeWindow());
        }
        if (thumbSelected >= thumbDirCount && thumbSelected < thumbFiles.size() &&
            FolderIndex::isSupportedImageExtension(thumbFiles[thumbSelected])) {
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
            if (m.galleryMode && m.rows > 0) {
                const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
                const ThumbTileBox curBox = m.tileAt(static_cast<size_t>(idx), thumbLayout.cellSize, pad);
                const float targetCx = curBox.x + curBox.w * 0.5f;
                const int targetRow = std::clamp(curBox.row + dy, 0, m.rows - 1);
                size_t rStart = 0, rEnd = 0;
                m.rowRange(targetRow, thumbFiles.size(), rStart, rEnd);
                if (rEnd > rStart) {
                    size_t bestIdx = rStart;
                    float bestDist = 1e9f;
                    for (size_t cand = rStart; cand < rEnd; cand++) {
                        const ThumbTileBox cb = m.tileAt(cand, thumbLayout.cellSize, pad);
                        const float dist = std::abs((cb.x + cb.w * 0.5f) - targetCx);
                        if (dist < bestDist) {
                            bestDist = dist;
                            bestIdx = cand;
                        }
                    }
                    idx = static_cast<ptrdiff_t>(bestIdx);
                }
            } else {
                idx = std::clamp<ptrdiff_t>(idx + static_cast<ptrdiff_t>(dy) * m.cols, 0, maxIdx);
            }
            moved = true;
        }
        if (const int page = std::exchange(pendingThumbPage, 0); page != 0) {
            const int pad = explorerChromeVisible ? 8 : thumbLayout.pageMargin;
            if (m.galleryMode && m.rows > 0) {
                const double targetScrollY = std::clamp(
                        thumbScrollY + static_cast<double>(page) * std::max(100.0, static_cast<double>(m.gridH) * 0.85),
                        0.0, m.maxScrollY);
                thumbScrollY = targetScrollY;
                int firstR = 0, lastR = -1;
                m.visibleRowRange(thumbScrollY, pad, firstR, lastR);
                size_t rStart = 0, rEnd = 0;
                m.rowRange(page > 0 ? lastR : firstR, thumbFiles.size(), rStart, rEnd);
                if (rEnd > rStart) {
                    idx = static_cast<ptrdiff_t>(rStart);
                }
                selectThumbnailIndex(static_cast<size_t>(idx), false);
                thumbQueueDirty = true;
                thumbGridDirty = true;
                uiDirty = true;
                needsRender = true;
                moved = false;
            } else {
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
        stopVideoPreview();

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
        state.minimalMode = !explorerChromeVisible;
        state.showFilenames = thumbCaptionsVisible;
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
                    const std::string fname = utf8FromPath(resolveFullPath(itemPath).filename());
                    if (platform::copyTextToClipboard(activeWindow(), fname)) {
                        showToast("Copied Filename", fname, ModalTone::Positive, 2000);
                    }
                }
                break;
            case platform::MenuAction::CopyPath:
                if (state.hasItem) {
                    const std::string full = utf8FromPath(resolveFullPath(itemPath));
                    if (platform::copyTextToClipboard(activeWindow(), full)) {
                        showToast("Copied Path", utf8FromPath(resolveFullPath(itemPath).filename()), ModalTone::Positive, 2000);
                    }
                }
                break;
            case platform::MenuAction::CopyImage:
                if (state.hasImage) {
                    if (copyImageToClipboard(activeWindow(), targetPath)) {
                        showToast("Copied Image", utf8FromPath(targetPath.filename()), ModalTone::Positive, 2000);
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
            case platform::MenuAction::ToggleMinimalMode:
                toggleExplorerChrome();
                break;
            case platform::MenuAction::ToggleFilenames:
                toggleThumbCaptions();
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
        stopVideoPreview();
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
            if (uiInScene) {
                scene->remove(uiEntity);
                uiInScene = false;
            }
            if (uiBuilt) {
                engine->destroy(uiEntity);
                utils::EntityManager::get().destroy(uiEntity);
                uiEntity = {};
                uiBuilt = false;
            } else if (uiEntity) {
                utils::EntityManager::get().destroy(uiEntity);
                uiEntity = {};
            }
            if (uiVertexBuffer != nullptr) {
                engine->destroy(uiVertexBuffer);
                uiVertexBuffer = nullptr;
            }
            if (uiIndexBuffer != nullptr) {
                engine->destroy(uiIndexBuffer);
                uiIndexBuffer = nullptr;
            }
            if (uiMaterialInstance != nullptr) {
                engine->destroy(uiMaterialInstance);
                uiMaterialInstance = nullptr;
            }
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
            engine = nullptr;
        }
        for (WindowSlot& slot : slots) {
            if (slot.window != nullptr) {
                glfwDestroyWindow(slot.window);
                slot.window = nullptr;
            }
        }
        windowHost.detachAndDestroy();
        log("Window closed cleanly");
    }
};

void SharedRuntime::ensureUiSharedInitialized(const float dpi) {
    if (engine == nullptr) return;
    if (uiIconArrayTexture == nullptr) {
        uiIconArrayTexture = filament::Texture::Builder()
                .width(UI_ICON_TEX_DIM)
                .height(UI_ICON_TEX_DIM)
                .depth(UI_ICON_SLOTS)
                .levels(1)
                .sampler(filament::Texture::Sampler::SAMPLER_2D_ARRAY)
                .format(filament::Texture::InternalFormat::RGBA8)
                .build(*engine);
        auto* blank = new std::vector<uint8_t>(static_cast<size_t>(UI_ICON_TEX_DIM) * UI_ICON_TEX_DIM * 4u, 0);
        filament::Texture::PixelBufferDescriptor zeroBuf(
                blank->data(), blank->size(),
                filament::Texture::Format::RGBA, filament::Texture::Type::UBYTE,
                [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); }, blank);
        uiIconArrayTexture->setImage(*engine, 0, 0, 0, 0, UI_ICON_TEX_DIM, UI_ICON_TEX_DIM, 1, std::move(zeroBuf));
    }
    if (!uiFont.isValid() || std::abs(uiFontDpi - dpi) > 0.05f) {
        uiFontDpi = dpi;
        uploadedFontGen = 0;
        uiFont.build(platform::defaultUiFontPath(), dpi, platform::defaultUiIconFontPath());
        syncUiFontTextureForAllWindows(nullptr);
    }
    ensureTemplateNavTreeLoaded();
}

void SharedRuntime::syncUiFontTextureForAllWindows(ViewerApp* initiator) {
    if (engine == nullptr || !uiFont.isValid()) return;
    const uint64_t gen = uiFont.atlasGeneration();
    if (uiFontTexture != nullptr && gen == uploadedFontGen) return;

    const uint32_t w = static_cast<uint32_t>(uiFont.atlasWidth());
    const uint32_t h = static_cast<uint32_t>(uiFont.atlasHeight());
    if (w == 0 || h == 0 || uiFont.atlasR8().empty()) return;

    filament::Texture* oldTex = uiFontTexture;
    uiFontTexture = filament::Texture::Builder()
            .width(w)
            .height(h)
            .levels(1)
            .sampler(filament::Texture::Sampler::SAMPLER_2D)
            .format(filament::Texture::InternalFormat::R8)
            .build(*engine);

    auto* kept = new std::vector<uint8_t>(uiFont.atlasR8());
    filament::Texture::PixelBufferDescriptor buf(
            kept->data(),
            kept->size(),
            filament::Texture::Format::R,
            filament::Texture::Type::UBYTE,
            [](void*, size_t, void* user) { delete static_cast<std::vector<uint8_t>*>(user); },
            kept);
    uiFontTexture->setImage(*engine, 0, std::move(buf));

    filament::TextureSampler sampler(
            filament::TextureSampler::MinFilter::LINEAR,
            filament::TextureSampler::MagFilter::LINEAR,
            filament::TextureSampler::WrapMode::CLAMP_TO_EDGE);
    for (auto& wptr : windows) {
        if (wptr && wptr->uiMaterialInstance != nullptr) {
            wptr->uiMaterialInstance->setParameter("fontAtlas", uiFontTexture, sampler);
            if (wptr.get() != initiator) {
                wptr->uiDirty = true;
                wptr->needsRender = true;
            }
        }
    }
    if (spareWindow && spareWindow->uiMaterialInstance != nullptr) {
        spareWindow->uiMaterialInstance->setParameter("fontAtlas", uiFontTexture, sampler);
        spareWindow->uiDirty = true;
    }
    if (initiator != nullptr && initiator->uiMaterialInstance != nullptr) {
        initiator->uiMaterialInstance->setParameter("fontAtlas", uiFontTexture, sampler);
    }
    uploadedFontGen = gen;

    if (oldTex != nullptr) {
        engine->flushAndWait();
        engine->destroy(oldTex);
    }
}

void ViewerApp::checkForDuplicates() {
    if (transferInProgress || showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = folderIndex.allFiles();
    log("Check for Duplicates started (images=" + std::to_string(files.size()) + ")");
    if (files.size() < 2) {
        showConfirmModal(ModalTone::Info, "Check for Duplicates",
                "No duplicate images were found in this folder.", "OK", "");
        return;
    }

    const std::string scanPrompt =
            "Scan " + std::to_string(files.size()) + " images in \"" +
            utf8FromPath(activeFolderPath().filename().empty() ? activeFolderPath() : activeFolderPath().filename()) +
            "\" for exact duplicates?";
    if (!showConfirmModal(ModalTone::Positive, "Scan for Duplicates?", scanPrompt, "Scan", "Cancel")) {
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
        showConfirmModal(ModalTone::Info, "Check for Duplicates",
                "No duplicate images were found in this folder.", "OK", "");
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
            try {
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
            } catch (const std::exception& e) {
                logError(std::string("Duplicate scan worker exception: ") + e.what());
            } catch (...) {
                logError("Duplicate scan worker unknown exception");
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
        showConfirmModal(ModalTone::Info, "Check for Duplicates",
                "No duplicate images were found in this folder.", "OK", "");
        return;
    }

    const std::string dupWord = (duplicates.size() == 1) ? "duplicate image" : "duplicate images";
    const std::string grpWord = (duplicateGroups == 1) ? "group" : "groups";
    const std::string prompt =
            "Found " + std::to_string(duplicates.size()) + " " + dupWord +
            " across " + std::to_string(duplicateGroups) + " " + grpWord +
            " (" + formatBytes(totalDuplicateBytes) + "). The oldest copy of each image will be kept.";

    if (!showConfirmModal(ModalTone::Danger, "Delete Duplicates?", prompt, "Delete Duplicates", "Cancel")) {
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
        try {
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
        } catch (const std::exception& e) {
            logError(std::string("Duplicate delete worker exception: ") + e.what());
        } catch (...) {
            logError("Duplicate delete worker unknown exception");
        }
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

    if (deletedCount > 0) {
        const std::string msg = std::to_string(deletedCount) +
                (deletedCount == 1 ? " duplicate moved to Recycle Bin" : " duplicates moved to Recycle Bin") +
                (failedCount > 0 ? (" (" + std::to_string(failedCount) + " failed)") : "");
        showToast("Duplicates Removed", msg,
                failedCount > 0 ? ModalTone::Warning : ModalTone::Positive, 2800);
    } else if (failedCount > 0) {
        showToast("Delete Failed", "Could not remove " + std::to_string(failedCount) + " duplicate(s).",
                ModalTone::Danger, 3000);
    }

    log("Check for Duplicates: recycled " + std::to_string(deletedCount) + " duplicate(s)"
            + (delCancelled ? " (canceled)" : "")
            + (failedCount > 0 ? (" (" + std::to_string(failedCount) + " failed)") : ""));
}

void ViewerApp::checkForSimilarImages() {
    if (transferInProgress || showingEmptyMessage) return;

    const std::vector<std::filesystem::path> files = folderIndex.allFiles();
    log("Find Visually Similar started (images=" + std::to_string(files.size()) + ")");
    if (files.size() < 2) {
        showConfirmModal(ModalTone::Info, "Find Visually Similar",
                "Need at least 2 images in this folder to compare.", "OK", "");
        return;
    }

    const std::string folderLabel = utf8FromPath(
            activeFolderPath().filename().empty() ? activeFolderPath() : activeFolderPath().filename());
    const std::string scanPrompt =
            "Analyze " + std::to_string(files.size()) + " images in \"" + folderLabel +
            "\" using perceptual hashing to find resized copies, format duplicates (PNG/JPG), and near-identical images?";
    if (!showConfirmModal(ModalTone::Custom, "Find Visually Similar?", scanPrompt, "Scan", "Cancel")) {
        return;
    }

    struct VisualMeta {
        std::filesystem::path path;
        PerceptualHash hash;
        int origW = 0;
        int origH = 0;
        float aspect = 1.0f;
        uint64_t fileSize = 0;
        uint64_t lastWriteTime = UINT64_MAX;
    };

    std::vector<VisualMeta> metas(files.size());
    std::mutex scanMutex;
    std::string scanFilename;
    std::atomic<size_t> nextIdx{0};
    std::atomic<size_t> completed{0};
    std::atomic<size_t> activeWorkers{0};

    transferInProgress = true;
    moveCancelRequested.store(false, std::memory_order_relaxed);
    resetCursorIdle(true);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    windowHost.openProgressDialog(toPlatformRect(mon), "Finding Visually Similar Images", files.size(), moveCancelRequested);

    const unsigned int hw = std::thread::hardware_concurrency();
    const size_t threadCount = std::min<size_t>(
            files.size(),
            static_cast<size_t>(std::clamp(hw == 0 ? 4u : hw, 2u, 8u)));
    activeWorkers.store(threadCount, std::memory_order_release);

    std::vector<std::thread> workers;
    workers.reserve(threadCount);
    for (size_t t = 0; t < threadCount; t++) {
        workers.emplace_back([&]() {
            try {
                for (;;) {
                    if (moveCancelRequested.load(std::memory_order_relaxed)) break;
                    const size_t i = nextIdx.fetch_add(1, std::memory_order_relaxed);
                    if (i >= files.size()) break;
                    const std::filesystem::path& p = files[i];
                    {
                        const std::lock_guard<std::mutex> lock(scanMutex);
                        scanFilename = utf8FromPath(p.filename());
                    }

                    VisualMeta vm;
                    vm.path = p;
                    const platform::FileTimes ft = platform::queryFileTimes(p);
                    if (ft.valid) {
                        vm.fileSize = ft.sizeBytes;
                        vm.lastWriteTime = ft.lastWriteTicks;
                    }
                    int pw = 0, ph = 0, pch = 0;
                    if (probeImageDimensions(p, pw, ph, pch) && pw > 0 && ph > 0) {
                        vm.origW = pw;
                        vm.origH = ph;
                        vm.aspect = static_cast<float>(pw) / static_cast<float>(ph);
                    }

                    // Fast path: reuse cached thumbnail PNG from ~/.epsydo/thumbs/ when fresh!
                    LoadedImage img;
                    const std::filesystem::path thumbPath = ThumbCache::cachePathFor(p);
                    std::error_code ec1, ec2;
                    if (std::filesystem::is_regular_file(thumbPath, ec1) && !ec1) {
                        const auto tTime = std::filesystem::last_write_time(thumbPath, ec1);
                        const auto sTime = std::filesystem::last_write_time(p, ec2);
                        if (!ec1 && !ec2 && tTime >= sTime) {
                            img = decodeImageFile(thumbPath);
                        }
                    }
                    if (img.pixels == nullptr) {
                        img = decodeImageFile(p);
                        if (img.pixels != nullptr && vm.origW == 0 && img.width > 0 && img.height > 0) {
                            vm.origW = img.width;
                            vm.origH = img.height;
                            vm.aspect = static_cast<float>(img.width) / static_cast<float>(img.height);
                        }
                    }
                    if (img.pixels != nullptr && img.width >= 4 && img.height >= 4) {
                        vm.hash = computePerceptualDHash(img.pixels, img.width, img.height);
                        if (vm.origW == 0) {
                            vm.origW = img.width;
                            vm.origH = img.height;
                            vm.aspect = static_cast<float>(img.width) / static_cast<float>(img.height);
                        }
                    }
                    metas[i] = std::move(vm);
                    completed.fetch_add(1, std::memory_order_relaxed);
                }
            } catch (const std::exception& e) {
                logError(std::string("Similar scan worker exception: ") + e.what());
            } catch (...) {
                logError("Similar scan worker unknown exception");
            }
            activeWorkers.fetch_sub(1, std::memory_order_acq_rel);
        });
    }

    size_t lastDisp = static_cast<size_t>(-1);
    int lastBar = -1;
    while (activeWorkers.load(std::memory_order_acquire) > 0) {
        windowHost.pumpDialogEvents(0);
        const bool canceling = moveCancelRequested.load(std::memory_order_relaxed);
        const size_t doneCount = completed.load(std::memory_order_relaxed);
        const size_t shownIdx = std::min(doneCount + 1, files.size());
        std::string statusText;
        if (!canceling && doneCount != lastDisp) {
            lastDisp = doneCount;
            std::string name;
            {
                const std::lock_guard<std::mutex> lock(scanMutex);
                name = scanFilename;
            }
            statusText = "Analyzing " + std::to_string(shownIdx) + " of "
                    + std::to_string(files.size()) + (name.empty() ? "" : (": " + name));
        }
        const int barPos = static_cast<int>(std::min(doneCount, files.size()) * 1000u);
        const int updateBar = (barPos != lastBar) ? (lastBar = barPos) : -1;
        if (!statusText.empty() || updateBar >= 0) {
            windowHost.updateProgressDialog(statusText, updateBar);
        }
        windowHost.pumpDialogEvents(15);
    }

    for (std::thread& w : workers) {
        if (w.joinable()) w.join();
    }
    const bool cancelled = moveCancelRequested.load(std::memory_order_relaxed);
    windowHost.closeProgressDialog();
    transferInProgress = false;
    resetCursorIdle(true);

    if (cancelled) {
        windowHost.focusSlot(activeSlot);
        return;
    }

    // Union-Find clustering across 128-bit dual perceptual dHash (distance <= 14 & compatible aspect ratio).
    const size_t n = metas.size();
    std::vector<size_t> parent(n);
    for (size_t i = 0; i < n; i++) parent[i] = i;
    auto findRoot = [&](size_t x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    auto unite = [&](size_t a, size_t b) {
        a = findRoot(a);
        b = findRoot(b);
        if (a != b) parent[b] = a;
    };

    constexpr int MAX_DHASH_DIST = 14;  // Out of 128 bits (~89%+ structural similarity)
    for (size_t i = 0; i < n; i++) {
        if (!metas[i].hash.valid) continue;
        for (size_t j = i + 1; j < n; j++) {
            if (!metas[j].hash.valid) continue;
            const float arRatio = std::max(metas[i].aspect, metas[j].aspect) /
                                  std::max(0.01f, std::min(metas[i].aspect, metas[j].aspect));
            if (arRatio > 1.25f) continue;
            if (perceptualHashDistance(metas[i].hash, metas[j].hash) <= MAX_DHASH_DIST) {
                unite(i, j);
            }
        }
    }

    std::unordered_map<size_t, std::vector<size_t>> clusters;
    for (size_t i = 0; i < n; i++) {
        if (!metas[i].hash.valid) continue;
        clusters[findRoot(i)].push_back(i);
    }

    std::vector<std::filesystem::path> grouped;
    std::vector<std::filesystem::path> lowerRes;
    size_t groupCount = 0;
    uint64_t lowerBytes = 0;

    for (auto& [root, members] : clusters) {
        if (members.size() < 2) continue;
        groupCount++;
        // Rank best copy first: highest pixel count, then largest file size, then oldest timestamp.
        std::sort(members.begin(), members.end(), [&](const size_t a, const size_t b) {
            const uint64_t pxA = static_cast<uint64_t>(std::max(0, metas[a].origW)) *
                                 static_cast<uint64_t>(std::max(0, metas[a].origH));
            const uint64_t pxB = static_cast<uint64_t>(std::max(0, metas[b].origW)) *
                                 static_cast<uint64_t>(std::max(0, metas[b].origH));
            if (pxA != pxB) return pxA > pxB;
            if (metas[a].fileSize != metas[b].fileSize) return metas[a].fileSize > metas[b].fileSize;
            return metas[a].lastWriteTime < metas[b].lastWriteTime;
        });
        for (size_t k = 0; k < members.size(); k++) {
            const VisualMeta& vm = metas[members[k]];
            grouped.push_back(vm.path);
            if (k > 0) {
                lowerRes.push_back(vm.path);
                lowerBytes += vm.fileSize;
            }
        }
    }

    windowHost.focusSlot(activeSlot);

    if (groupCount == 0) {
        showConfirmModal(ModalTone::Info, "Find Visually Similar",
                "No visually similar images were found in this folder.", "OK", "");
        return;
    }

    const std::string grpWord = (groupCount == 1) ? "similar group" : "similar groups";
    const std::string prompt =
            "Found " + std::to_string(grouped.size()) + " images across " + std::to_string(groupCount) + " " + grpWord +
            " (" + std::to_string(lowerRes.size()) + " lower-res / redundant copies, " + formatBytes(lowerBytes) + "). "
            "Show them grouped side-by-side in the grid so you can inspect them or clean up from Tools?";

    if (!showConfirmModal(ModalTone::Custom, "Visually Similar Images Found", prompt, "Show Grouped", "Cancel")) {
        return;
    }

    similarReviewActive = true;
    similarGroupedPaths = std::move(grouped);
    similarLowerResPaths = std::move(lowerRes);
    similarGroupCount = groupCount;
    similarLowerResBytes = lowerBytes;
    if (!thumbnailMode) {
        enterThumbnailMode();
    }
    applyActiveFiltersAndRefresh(true);
    showToast("Similar Review Active",
            std::to_string(similarGroupCount) + " groups shown · Use Tools to clean up or Esc to exit",
            ModalTone::Custom, 3200);
}

void ViewerApp::recycleSimilarLowerRes() {
    if (!similarReviewActive || similarLowerResPaths.empty() || transferInProgress) return;

    std::vector<std::filesystem::path> targets;
    uint64_t totalBytes = 0;
    std::error_code ec;
    for (const auto& p : similarLowerResPaths) {
        if (std::filesystem::exists(p, ec) && !ec) {
            targets.push_back(p);
            const auto ft = platform::queryFileTimes(p);
            if (ft.valid) totalBytes += ft.sizeBytes;
        }
        ec.clear();
    }
    if (targets.empty()) {
        showConfirmModal(ModalTone::Info, "Similar Cleanup",
                "All lower-resolution copies have already been removed.", "OK", "");
        return;
    }

    const std::string prompt =
            "Send " + std::to_string(targets.size()) +
            (targets.size() == 1 ? " lower-resolution copy (" : " lower-resolution copies (") +
            formatBytes(totalBytes) + ") to the Recycle Bin? The highest-resolution copy in each group will be kept.";
    if (!showConfirmModal(ModalTone::Danger, "Recycle Lower-Res Copies?", prompt, "Recycle", "Cancel")) {
        return;
    }

    std::mutex delMutex;
    std::vector<std::filesystem::path> succeeded;
    int failedCount = 0;
    std::atomic<bool> delDone{false};
    std::atomic<size_t> delStarted{0};
    std::string delName;

    transferInProgress = true;
    moveCancelRequested.store(false, std::memory_order_relaxed);
    resetCursorIdle(true);
    const MonitorBounds mon = monitorForWindow(activeWindow());
    windowHost.openProgressDialog(toPlatformRect(mon), "Recycling Lower-Res Copies", targets.size(), moveCancelRequested);

    std::thread delWorker([&]() {
        try {
            platform::BatchRecycleCallbacks cb;
            cb.cancelRequested = &moveCancelRequested;
            cb.onItemStarting = [&](const size_t, const std::filesystem::path& path) {
                {
                    const std::lock_guard<std::mutex> lock(delMutex);
                    delName = utf8FromPath(path.filename());
                }
                delStarted.fetch_add(1, std::memory_order_relaxed);
            };
            cb.onItemFinished = [&](const size_t, const std::filesystem::path& path, const bool ok, const std::string&) {
                const std::lock_guard<std::mutex> lock(delMutex);
                if (ok) succeeded.push_back(path);
                else failedCount++;
            };
            platform::recycleFilesToTrash(nullptr, targets, cb);
        } catch (...) {
        }
        delDone.store(true, std::memory_order_release);
    });

    size_t lastDisp = 0;
    while (!delDone.load(std::memory_order_acquire)) {
        windowHost.pumpDialogEvents(0);
        const size_t started = delStarted.load(std::memory_order_relaxed);
        if (started != lastDisp && started > 0) {
            lastDisp = started;
            std::string name;
            {
                const std::lock_guard<std::mutex> lock(delMutex);
                name = delName;
            }
            windowHost.updateProgressDialog(
                    "Recycling " + std::to_string(std::min(started, targets.size())) + " of " +
                    std::to_string(targets.size()) + ": " + name,
                    static_cast<int>(std::min(started, targets.size()) * 1000u));
        }
        windowHost.pumpDialogEvents(15);
    }
    if (delWorker.joinable()) delWorker.join();
    windowHost.closeProgressDialog();
    transferInProgress = false;
    folderWatcher.clearPending();
    resetCursorIdle(true);

    if (!succeeded.empty()) {
        favorites.removeBatch(succeeded);
        folderIndex.removeFiles(succeeded);
    }
    clearAllFilters(true);
    windowHost.focusSlot(activeSlot);

    if (!succeeded.empty()) {
        showToast("Lower-Res Copies Recycled",
                std::to_string(succeeded.size()) +
                (succeeded.size() == 1 ? " image moved to Recycle Bin" : " images moved to Recycle Bin"),
                failedCount > 0 ? ModalTone::Warning : ModalTone::Positive, 2800);
    } else if (failedCount > 0) {
        showToast("Recycle Failed", "Could not recycle " + std::to_string(failedCount) + " image(s).",
                ModalTone::Danger, 3000);
    }
}

void onChar(GLFWwindow* window, const unsigned int codepoint) {
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;
    const bool modalInput = app->modalActive && app->modalState.config.hasInput;
    const bool searchInput = !app->modalActive && app->thumbnailMode && app->searchFocused;
    if (!modalInput && !searchInput) return;
    if (codepoint < 32u || codepoint == 127u) return;

    std::string utf8;
    if (codepoint < 0x80u) {
        utf8.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800u) {
        utf8.push_back(static_cast<char>(0xC0u | (codepoint >> 6)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint < 0x10000u) {
        utf8.push_back(static_cast<char>(0xE0u | (codepoint >> 12)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    } else if (codepoint <= 0x10FFFFu) {
        utf8.push_back(static_cast<char>(0xF0u | (codepoint >> 18)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 12) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | ((codepoint >> 6) & 0x3Fu)));
        utf8.push_back(static_cast<char>(0x80u | (codepoint & 0x3Fu)));
    }
    if (!utf8.empty()) {
        if (modalInput) {
            app->modalState.insertUtf8(utf8);
            app->uiDirty = true;
            app->needsRender = true;
        } else if (searchInput) {
            if (codepoint == '/' && std::exchange(app->ignoreNextSearchSlash, false)) {
                return;
            }
            const size_t pos = std::min(app->searchCaretPos, app->searchQuery.size());
            app->searchQuery.insert(pos, utf8);
            app->searchCaretPos = pos + utf8.size();
            app->searchCaretEpoch = std::chrono::steady_clock::now();
            app->applyActiveFiltersAndRefresh(true);
        }
    }
}

void onKey(GLFWwindow* window, const int key, int, const int action, const int mods) {
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;

    if (app->modalActive) {
        if (action != GLFW_PRESS && action != GLFW_REPEAT) return;
        const bool shift = (mods & GLFW_MOD_SHIFT) != 0;
        const bool ctrl = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
        if (action == GLFW_PRESS) {
            if (key == GLFW_KEY_ESCAPE) {
                app->modalState.accepted = false;
                app->modalState.finished = true;
                return;
            }
            if (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER) {
                app->tryConfirmActiveModal();
                return;
            }
        }
        if (app->modalState.config.hasInput) {
            if (ctrl && key == GLFW_KEY_A) {
                app->modalState.selectAll();
            } else if (ctrl && key == GLFW_KEY_C) {
                if (app->modalState.hasSelection()) {
                    platform::copyTextToClipboard(window, app->modalState.selectedText());
                }
            } else if (ctrl && key == GLFW_KEY_X) {
                if (app->modalState.hasSelection()) {
                    platform::copyTextToClipboard(window, app->modalState.selectedText());
                    app->modalState.deleteSelection();
                }
            } else if (ctrl && key == GLFW_KEY_V) {
                if (const char* clip = glfwGetClipboardString(window); clip != nullptr && *clip != '\0') {
                    std::string clean;
                    for (const char* p = clip; *p != '\0'; ++p) {
                        if (*p == '\r' || *p == '\n') break;
                        clean.push_back(*p);
                    }
                    app->modalState.insertUtf8(clean);
                }
            } else if (key == GLFW_KEY_BACKSPACE) {
                app->modalState.backspace();
            } else if (key == GLFW_KEY_DELETE) {
                app->modalState.deleteForward();
            } else if (key == GLFW_KEY_LEFT) {
                app->modalState.moveLeft(shift);
            } else if (key == GLFW_KEY_RIGHT) {
                app->modalState.moveRight(shift);
            } else if (key == GLFW_KEY_HOME) {
                app->modalState.moveHome(shift);
            } else if (key == GLFW_KEY_END) {
                app->modalState.moveEnd(shift);
            }
            app->uiDirty = true;
            app->needsRender = true;
        }
        return;
    }

    if (app->transferInProgress) return;
    const bool noMods = (mods & (GLFW_MOD_CONTROL | GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;
    const bool ctrlOnly = (mods & GLFW_MOD_CONTROL) != 0 && (mods & (GLFW_MOD_ALT | GLFW_MOD_SUPER)) == 0;

    // Live instant search box editing in Explorer View.
    if (app->thumbnailMode && app->searchFocused) {
        if (action != GLFW_PRESS && action != GLFW_REPEAT) return;
        if (action == GLFW_PRESS && key == GLFW_KEY_ESCAPE) {
            app->searchQuery.clear();
            app->searchCaretPos = 0;
            app->searchFocused = false;
            app->applyActiveFiltersAndRefresh(true);
            return;
        }
        if (action == GLFW_PRESS && (key == GLFW_KEY_ENTER || key == GLFW_KEY_KP_ENTER)) {
            app->searchFocused = false;
            app->uiDirty = true;
            app->needsRender = true;
            return;
        }
        if (key == GLFW_KEY_BACKSPACE) {
            if (app->searchCaretPos > 0 && !app->searchQuery.empty()) {
                size_t prev = std::min(app->searchCaretPos, app->searchQuery.size());
                do { prev--; } while (prev > 0 && (static_cast<unsigned char>(app->searchQuery[prev]) & 0xC0u) == 0x80u);
                app->searchQuery.erase(prev, std::min(app->searchCaretPos, app->searchQuery.size()) - prev);
                app->searchCaretPos = prev;
                app->searchCaretEpoch = std::chrono::steady_clock::now();
                app->applyActiveFiltersAndRefresh(true);
            }
            return;
        }
        if (key == GLFW_KEY_DELETE) {
            if (app->searchCaretPos < app->searchQuery.size()) {
                size_t next = app->searchCaretPos + 1;
                while (next < app->searchQuery.size() && (static_cast<unsigned char>(app->searchQuery[next]) & 0xC0u) == 0x80u) next++;
                app->searchQuery.erase(app->searchCaretPos, next - app->searchCaretPos);
                app->searchCaretEpoch = std::chrono::steady_clock::now();
                app->applyActiveFiltersAndRefresh(true);
            }
            return;
        }
        if (key == GLFW_KEY_LEFT) {
            if (app->searchCaretPos > 0) {
                do { app->searchCaretPos--; } while (app->searchCaretPos > 0 &&
                        (static_cast<unsigned char>(app->searchQuery[app->searchCaretPos]) & 0xC0u) == 0x80u);
                app->searchCaretEpoch = std::chrono::steady_clock::now();
                app->uiDirty = true;
                app->needsRender = true;
            }
            return;
        }
        if (key == GLFW_KEY_RIGHT) {
            if (app->searchCaretPos < app->searchQuery.size()) {
                do { app->searchCaretPos++; } while (app->searchCaretPos < app->searchQuery.size() &&
                        (static_cast<unsigned char>(app->searchQuery[app->searchCaretPos]) & 0xC0u) == 0x80u);
                app->searchCaretEpoch = std::chrono::steady_clock::now();
                app->uiDirty = true;
                app->needsRender = true;
            }
            return;
        }
        if (key == GLFW_KEY_HOME) {
            app->searchCaretPos = 0;
            app->searchCaretEpoch = std::chrono::steady_clock::now();
            app->uiDirty = true;
            app->needsRender = true;
            return;
        }
        if (key == GLFW_KEY_END) {
            app->searchCaretPos = app->searchQuery.size();
            app->searchCaretEpoch = std::chrono::steady_clock::now();
            app->uiDirty = true;
            app->needsRender = true;
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_V) {
            if (const char* clip = glfwGetClipboardString(window); clip != nullptr && *clip != '\0') {
                std::string clean;
                for (const char* p = clip; *p != '\0'; ++p) {
                    if (*p == '\r' || *p == '\n') break;
                    clean.push_back(*p);
                }
                const size_t pos = std::min(app->searchCaretPos, app->searchQuery.size());
                app->searchQuery.insert(pos, clean);
                app->searchCaretPos = pos + clean.size();
                app->searchCaretEpoch = std::chrono::steady_clock::now();
                app->applyActiveFiltersAndRefresh(true);
            }
            return;
        }
        if (ctrlOnly && key == GLFW_KEY_A) {
            app->searchQuery.clear();
            app->searchCaretPos = 0;
            app->applyActiveFiltersAndRefresh(true);
            return;
        }
        return;
    }

    if (action == GLFW_PRESS) {
        if ((ctrlOnly && key == GLFW_KEY_F) || (noMods && key == GLFW_KEY_SLASH)) {
            if (app->thumbnailMode && app->explorerChromeVisible) {
                app->closeDropdown();
                app->searchFocused = true;
                app->ignoreNextSearchSlash = (key == GLFW_KEY_SLASH);
                app->searchCaretPos = app->searchQuery.size();
                app->searchCaretEpoch = std::chrono::steady_clock::now();
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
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
        if ((key == GLFW_KEY_D || key == GLFW_KEY_DELETE) && noMods) {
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
        if ((key == GLFW_KEY_N && noMods) || (key == GLFW_KEY_F9 && noMods)) {
            if (app->thumbnailMode) {
                app->toggleExplorerChromeRequested = true;
            }
            return;
        }
        if (key == GLFW_KEY_C && noMods && app->thumbnailMode) {
            app->toggleCaptionsRequested = true;
            return;
        }
        if (key == GLFW_KEY_G && noMods && app->thumbnailMode) {
            app->toggleGalleryModeRequested = true;
            return;
        }
        if (key == GLFW_KEY_T && ctrlOnly && app->thumbnailMode) {
            app->newTabRequested = true;
            return;
        }
        if (key == GLFW_KEY_W && ctrlOnly && app->thumbnailMode) {
            app->closeTabRequested = true;
            return;
        }
        if (key == GLFW_KEY_TAB && (mods & GLFW_MOD_CONTROL) != 0 && app->thumbnailMode) {
            app->cycleTabDelta += ((mods & GLFW_MOD_SHIFT) != 0) ? -1 : 1;
            return;
        }
        if (key == GLFW_KEY_LEFT && (mods & GLFW_MOD_ALT) != 0 && app->thumbnailMode) {
            app->navBackRequested = true;
            return;
        }
        if (key == GLFW_KEY_RIGHT && (mods & GLFW_MOD_ALT) != 0 && app->thumbnailMode) {
            app->navForwardRequested = true;
            return;
        }
        if (key == GLFW_KEY_F5 && noMods && app->thumbnailMode) {
            app->refreshFolderRequested = true;
            return;
        }
        if (key == GLFW_KEY_ESCAPE) {
            if (app->openDropdown != ExplorerDropdownKind::None) {
                app->closeDropdown();
            } else if (app->thumbnailMode && app->explorerState.hasActiveFilter()) {
                app->clearAllFilters(true);
            } else if (app->tabDragging) {
                app->cancelTabDrag();
            } else if (app->windowHost.isMetadataWindowOpen()) {
                app->closeMetadataWindow();
            } else if (app->slideshowActive) {
                app->stopSlideshow(true);
            } else if (!app->thumbnailMode) {
                // Image View: return to Explorer View if opened from Explorer; otherwise quit.
                if (app->launchedIntoExplorer) {
                    app->toggleThumbnailModeRequested = true;
                } else {
                    app->closeRequested = true;
                }
            } else {
                // Explorer/Thumbnail View: return to Image View if opened via T from an image; otherwise quit.
                if (!app->launchedIntoExplorer && app->hasLoadedImage) {
                    app->toggleThumbnailModeRequested = true;
                } else {
                    app->closeRequested = true;
                }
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
    if (app == nullptr || window != app->activeWindow()) return;

    if (app->modalActive) {
        if (button != GLFW_MOUSE_BUTTON_LEFT) return;
        double cx = 0.0, cy = 0.0;
        glfwGetCursorPos(window, &cx, &cy);
        const ModalHitId hit = hitTestModalDialog(
                app->modalLayout, app->modalState, static_cast<float>(cx), static_cast<float>(cy));
        if (action == GLFW_PRESS) {
            if (hit == ModalHitId::InputBox && app->modalState.config.hasInput) {
                const size_t pos = app->modalState.byteIndexForInputX(
                        app->modalLayout, app->shared->uiFont, static_cast<float>(cx));
                app->modalState.clearSelectionTo(pos);
                app->modalState.draggingSelection = true;
            } else if (hit == ModalHitId::CancelButton || hit == ModalHitId::ConfirmButton) {
                app->modalState.pressed = hit;
            }
            app->uiDirty = true;
            app->needsRender = true;
        } else if (action == GLFW_RELEASE) {
            app->modalState.draggingSelection = false;
            const ModalHitId pressed = std::exchange(app->modalState.pressed, ModalHitId::None);
            app->uiDirty = true;
            app->needsRender = true;
            if (pressed == hit) {
                if (hit == ModalHitId::CancelButton) {
                    app->modalState.accepted = false;
                    app->modalState.finished = true;
                } else if (hit == ModalHitId::ConfirmButton) {
                    app->tryConfirmActiveModal();
                }
            }
        }
        return;
    }

    if (app->transferInProgress) return;

    if (button == GLFW_MOUSE_BUTTON_LEFT && action == GLFW_PRESS &&
        app->hasActiveToast() && app->toastLayout.card.valid()) {
        double cx = 0.0, cy = 0.0;
        glfwGetCursorPos(window, &cx, &cy);
        if (app->toastLayout.card.contains(static_cast<float>(cx), static_cast<float>(cy))) {
            app->dismissToast();
            return;
        }
    }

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

    double cx = 0.0;
    double cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    const bool middleClick = (button == GLFW_MOUSE_BUTTON_MIDDLE);

    if ((button == GLFW_MOUSE_BUTTON_LEFT || button == GLFW_MOUSE_BUTTON_MIDDLE) && action == GLFW_RELEASE) {
        if (button == GLFW_MOUSE_BUTTON_LEFT) {
            if (app->tabDragging) {
                app->cancelTabDrag();
                return;
            }
            if (app->navSplitterDragging) {
                app->navSplitterDragging = false;
                app->saveSettings();
            }
            if (app->navScrollbarDragging) {
                app->navScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
            }
            if (app->gridScrollbarDragging) {
                app->gridScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
            }
            if (std::exchange(app->pendingDoubleClickOpen, false)) {
                const int releaseHit = app->hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
                if (releaseHit >= 0 && static_cast<size_t>(releaseHit) == app->lastClickedThumb) {
                    app->openSelectedThumbRequested = true;
                }
                return;
            }
        }
        if (app->explorerPressedHit.action != ExplorerActionId::None &&
            middleClick == app->explorerPressedMiddle) {
            const ExplorerHitResult pressed = std::exchange(app->explorerPressedHit, {});
            app->explorerPressedMiddle = false;
            app->explorerState.pressed = {};
            app->uiDirty = true;
            app->needsRender = true;

            const ExplorerHitResult releaseHit = hitTestExplorerUi(
                    app->explorerRegions, app->explorerState, static_cast<float>(cx), static_cast<float>(cy));
            if (releaseHit.action == pressed.action &&
                releaseHit.index == pressed.index &&
                releaseHit.nodeId == pressed.nodeId) {
                app->handleExplorerAction(pressed, middleClick);
            }
        }
        return;
    }

    if ((button != GLFW_MOUSE_BUTTON_LEFT && button != GLFW_MOUSE_BUTTON_MIDDLE) || action != GLFW_PRESS) return;

    const ExplorerHitResult uiHit = hitTestExplorerUi(
            app->explorerRegions, app->explorerState, static_cast<float>(cx), static_cast<float>(cy));
    if (uiHit.action == ExplorerActionId::SearchClear && !middleClick) {
        app->searchQuery.clear();
        app->searchCaretPos = 0;
        app->searchCaretEpoch = std::chrono::steady_clock::now();
        app->applyActiveFiltersAndRefresh(true);
        return;
    }
    if (uiHit.action == ExplorerActionId::SearchBoxClick && !middleClick) {
        app->closeDropdown();
        app->searchFocused = true;
        app->searchCaretPos = app->searchQuery.size();
        app->searchCaretEpoch = std::chrono::steady_clock::now();
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (app->searchFocused) {
        app->searchFocused = false;
        app->uiDirty = true;
        app->needsRender = true;
    }
    if (uiHit.action == ExplorerActionId::DropdownDismiss) {
        app->closeDropdown();
        return;
    }
    if (uiHit.action == ExplorerActionId::DropdownBackdrop) {
        return;
    }
    if (!middleClick &&
        (uiHit.action == ExplorerActionId::CmdSortMenu ||
         uiHit.action == ExplorerActionId::CmdViewMenu ||
         uiHit.action == ExplorerActionId::CmdFilterMenu ||
         uiHit.action == ExplorerActionId::CmdToolsMenu)) {
        app->handleExplorerAction(uiHit, false);
        return;
    }
    if (uiHit.action == ExplorerActionId::NavSplitter && !middleClick) {
        app->navSplitterDragging = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::NavScrollbarUp && !middleClick) {
        const float step = std::max(28.0f, app->explorerRegions.navRowHeight * 3.0f);
        app->navScrollY = std::clamp(app->navScrollY - step, 0.0f, app->explorerRegions.navMaxScrollY);
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::NavScrollbarDown && !middleClick) {
        const float step = std::max(28.0f, app->explorerRegions.navRowHeight * 3.0f);
        app->navScrollY = std::clamp(app->navScrollY + step, 0.0f, app->explorerRegions.navMaxScrollY);
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::NavScrollbar && !middleClick) {
        const UiRect& th = app->explorerRegions.navScrollbarThumb;
        app->navScrollbarDragging = true;
        if (th.valid() && static_cast<float>(cy) >= th.y0 && static_cast<float>(cy) <= th.y1) {
            app->navScrollbarDragOffsetY = static_cast<float>(cy) - th.y0;
        } else {
            app->navScrollbarDragOffsetY = th.height() * 0.5f;
            app->scrollNavToThumbTop(static_cast<float>(cy) - app->navScrollbarDragOffsetY);
        }
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::GridScrollbarUp && !middleClick) {
        const double step = static_cast<double>(std::max(1, app->thumbLayout.cellSize + app->thumbLayout.thumbGap)) * 0.6;
        app->thumbScrollY = std::clamp(app->thumbScrollY - step, 0.0, app->explorerState.gridMaxScrollY);
        app->thumbQueueDirty = true;
        app->thumbGridDirty = true;
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::GridScrollbarDown && !middleClick) {
        const double step = static_cast<double>(std::max(1, app->thumbLayout.cellSize + app->thumbLayout.thumbGap)) * 0.6;
        app->thumbScrollY = std::clamp(app->thumbScrollY + step, 0.0, app->explorerState.gridMaxScrollY);
        app->thumbQueueDirty = true;
        app->thumbGridDirty = true;
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    if (uiHit.action == ExplorerActionId::GridScrollbar && !middleClick) {
        const UiRect& th = app->explorerRegions.gridScrollbarThumb;
        app->gridScrollbarDragging = true;
        if (th.valid() && static_cast<float>(cy) >= th.y0 && static_cast<float>(cy) <= th.y1) {
            app->gridScrollbarDragOffsetY = static_cast<float>(cy) - th.y0;
        } else {
            app->gridScrollbarDragOffsetY = th.height() * 0.5f;
            app->scrollGridToThumbTop(static_cast<float>(cy) - app->gridScrollbarDragOffsetY);
        }
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }
    // Switching tabs with left-click fires immediately on press and arms tab drag/tear-off;
    // all window/toolbar/nav buttons arm on press and execute on mouse-up.
    if (uiHit.action == ExplorerActionId::TabSelect && !middleClick) {
        app->handleExplorerAction(uiHit, false);
        if (uiHit.index >= 0 && static_cast<size_t>(uiHit.index) < app->explorerTabs.size()) {
            app->tabDragging = true;
            app->tabDragIndex = static_cast<size_t>(uiHit.index);
            app->tabDragStartX = static_cast<float>(cx);
            app->tabDragStartY = static_cast<float>(cy);
            app->tabDragOffsetX = 0.0f;
            app->tabDragDetachThresholdDip = 10.0f;
            if (app->tabDragIndex < app->explorerRegions.tabRects.size()) {
                app->tabDragGrabOffsetX = std::clamp(
                        static_cast<float>(cx) - app->explorerRegions.tabRects[app->tabDragIndex].x0,
                        16.0f, 180.0f);
            } else {
                app->tabDragGrabOffsetX = 60.0f;
            }
            app->windowHost.setMouseCapture(app->activeSlot, true);
        }
        return;
    }
    if (uiHit.action != ExplorerActionId::None &&
        uiHit.action != ExplorerActionId::GridArea &&
        uiHit.action != ExplorerActionId::CaptionDrag) {
        app->explorerPressedHit = uiHit;
        app->explorerPressedMiddle = middleClick;
        app->explorerState.pressed = uiHit;
        app->uiDirty = true;
        app->needsRender = true;
        return;
    }

    const int hit = app->hitTestThumbnail(static_cast<int>(cx), static_cast<int>(cy));
    if (hit < 0) return;

    const size_t hitIdx = static_cast<size_t>(hit);
    if (middleClick) {
        if (hitIdx < app->thumbFiles.size() && app->isThumbDirectory(hitIdx)) {
            app->openNewExplorerTab(app->thumbFiles[hitIdx]);
        }
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - app->lastClickTime).count();
    const bool isDoubleClick = (hitIdx == app->lastClickedThumb &&
            elapsedMs >= 0 && elapsedMs <= static_cast<long long>(app->windowHost.doubleClickTimeMs()));

    app->lastClickedThumb = hitIdx;
    app->lastClickTime = now;
    app->selectThumbnailIndex(hitIdx, false);
    app->uiDirty = true;
    app->pendingDoubleClickOpen = isDoubleClick;
}

void onCursorPos(GLFWwindow* window, const double xpos, const double ypos) {
    auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || window != app->activeWindow()) return;

    if (app->modalActive) {
        if (app->modalState.draggingSelection && app->modalState.config.hasInput) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->modalState.draggingSelection = false;
            } else {
                app->modalState.caretPos = app->modalState.byteIndexForInputX(
                        app->modalLayout, app->shared->uiFont, static_cast<float>(xpos));
                app->modalState.resetBlink();
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
        }
        const ModalHitId hit = hitTestModalDialog(
                app->modalLayout, app->modalState, static_cast<float>(xpos), static_cast<float>(ypos));
        if (hit != app->modalState.hovered) {
            app->modalState.hovered = hit;
            app->uiDirty = true;
            app->needsRender = true;
        }
        const platform::CursorShape shape =
                (hit == ModalHitId::CancelButton || hit == ModalHitId::ConfirmButton)
                        ? platform::CursorShape::Hand
                        : platform::CursorShape::Arrow;
        app->windowHost.setCursorShape(app->activeSlot, shape);
        return;
    }

    if (app->hasActiveToast() && app->toastLayout.card.valid()) {
        const float mx = static_cast<float>(xpos);
        const float my = static_cast<float>(ypos);
        const bool overCard = app->toastLayout.card.contains(mx, my);
        const bool overClose = app->toastLayout.closeBtn.contains(mx, my);
        if (overCard != app->toastHovered || overClose != app->toastCloseHovered) {
            app->toastHovered = overCard;
            app->toastCloseHovered = overClose;
            app->uiDirty = true;
            app->needsRender = true;
        }
        if (overCard) {
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Hand);
            return;
        }
    } else if (app->toastHovered || app->toastCloseHovered) {
        app->toastHovered = false;
        app->toastCloseHovered = false;
    }

    if (app->thumbnailMode) {
        if (app->tabDragging) {
            if (!platform::isPrimaryMouseButtonDown()) {
                app->cancelTabDrag();
                return;
            }
            const float mx = static_cast<float>(xpos);
            const float my = static_cast<float>(ypos);

            // Dragging the only tab moves the whole window; when another Explorer window is open,
            // use our live drag loop so hovering over another window's tab bar snaps it right in!
            if (app->explorerTabs.size() <= 1) {
                if (std::hypot(mx - app->tabDragStartX, my - app->tabDragStartY) > 6.0f) {
                    const int grabX = std::clamp(static_cast<int>(std::lround(app->tabDragStartX)), 12,
                            std::max(12, app->active().viewportWidth - 12));
                    const int grabY = std::clamp(static_cast<int>(std::lround(app->tabDragStartY)), 8, 44);
                    app->cancelTabDrag();
                    if (app->shared != nullptr && app->shared->windows.size() > 1) {
                        app->tearOffDragActive = true;
                        app->tearOffDragGrabX = grabX;
                        app->tearOffDragGrabY = grabY;
                        app->tearOffSourceWindow = nullptr;
                        app->tearOffLeftSourceTabBar = true;
                        app->tearOffLastWinX = INT32_MIN;
                        app->tearOffLastWinY = INT32_MIN;
                    } else {
                        app->windowHost.beginWindowDrag(app->activeSlot);
                    }
                }
                return;
            }

            const float dpi = std::max(1.0f, app->explorerRegions.dpiScale);
            const UiRect& tb = app->explorerRegions.titleBar;
            // If this tab just snapped in from slightly below/above the tab bar and the cursor
            // moves into the tab bar interior, re-anchor tabDragStartY so entering from an edge
            // never immediately re-triggers tear-off.
            if ((app->tabDragStartY < tb.y0 || app->tabDragStartY > tb.y1) &&
                my >= tb.y0 && my <= tb.y1) {
                app->tabDragStartY = my;
            }
            const float detachPx = std::round(app->tabDragDetachThresholdDip * dpi);
            const float dy = my - app->tabDragStartY;
            const bool movingIntoBar =
                    (app->tabDragStartY > tb.y1 && dy < 0.0f) ||
                    (app->tabDragStartY < tb.y0 && dy > 0.0f);
            const bool pulledOffTabBar =
                    (!movingIntoBar && std::abs(dy) >= detachPx) ||
                    (mx < -detachPx) ||
                    (mx > static_cast<float>(app->active().viewportWidth) + detachPx);
            if (pulledOffTabBar) {
                // Immediately detach & spawn the new window right under the cursor (no preview box!).
                const size_t draggedIdx = app->tabDragIndex;
                app->cancelTabDrag();
                app->detachTabToNewWindow(draggedIdx, mx, my);
                return;
            }

            if (app->tabDragIndex < app->explorerRegions.tabRects.size()) {
                app->tabDragOffsetX = mx - app->tabDragStartX;
                const UiRect& curTabR = app->explorerRegions.tabRects[app->tabDragIndex];
                const float draggedCenter = (curTabR.x0 + curTabR.x1) * 0.5f + app->tabDragOffsetX;
                if (app->tabDragIndex > 0) {
                    const UiRect& leftR = app->explorerRegions.tabRects[app->tabDragIndex - 1];
                    if (draggedCenter < (leftR.x0 + leftR.x1) * 0.5f) {
                        const float pitch = curTabR.x0 - leftR.x0;
                        std::swap(app->explorerTabs[app->tabDragIndex], app->explorerTabs[app->tabDragIndex - 1]);
                        app->tabDragIndex--;
                        app->activeTabIndex = app->tabDragIndex;
                        app->tabDragStartX -= pitch;
                        app->tabDragOffsetX = mx - app->tabDragStartX;
                    }
                }
                if (app->tabDragIndex + 1 < app->explorerTabs.size() &&
                    app->tabDragIndex + 1 < app->explorerRegions.tabRects.size()) {
                    const UiRect& rightR = app->explorerRegions.tabRects[app->tabDragIndex + 1];
                    if (draggedCenter > (rightR.x0 + rightR.x1) * 0.5f) {
                        const float pitch = rightR.x0 - curTabR.x0;
                        std::swap(app->explorerTabs[app->tabDragIndex], app->explorerTabs[app->tabDragIndex + 1]);
                        app->tabDragIndex++;
                        app->activeTabIndex = app->tabDragIndex;
                        app->tabDragStartX += pitch;
                        app->tabDragOffsetX = mx - app->tabDragStartX;
                    }
                }
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Hand);
            app->uiDirty = true;
            app->needsRender = true;
            return;
        }
        if (app->navSplitterDragging) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->navSplitterDragging = false;
                app->saveSettings();
                return;
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::ResizeEW);
            const float dpi = std::max(1.0f, app->explorerRegions.dpiScale);
            const int newDip = std::clamp(static_cast<int>(std::lround(xpos / dpi)), 140, 520);
            if (newDip != app->navPaneWidthDip) {
                app->navPaneWidthDip = newDip;
                app->prepareExplorerStateAndRegions(app->active().viewportWidth, app->active().viewportHeight);
                app->thumbQueueDirty = true;
                app->thumbGridDirty = true;
                app->uiDirty = true;
                app->needsRender = true;
            }
            return;
        }
        if (app->navScrollbarDragging) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->navScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Arrow);
            app->scrollNavToThumbTop(static_cast<float>(ypos) - app->navScrollbarDragOffsetY);
            return;
        }
        if (app->gridScrollbarDragging) {
            if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS) {
                app->gridScrollbarDragging = false;
                app->uiDirty = true;
                app->needsRender = true;
                return;
            }
            app->windowHost.setCursorShape(app->activeSlot, platform::CursorShape::Arrow);
            app->scrollGridToThumbTop(static_cast<float>(ypos) - app->gridScrollbarDragOffsetY);
            return;
        }

        const ExplorerHitResult hit = hitTestExplorerUi(
                app->explorerRegions, app->explorerState, static_cast<float>(xpos), static_cast<float>(ypos));
        // When a toolbar dropdown is open, hovering onto another dropdown trigger smoothly switches menus.
        if (app->openDropdown != ExplorerDropdownKind::None) {
            if (hit.action == ExplorerActionId::CmdSortMenu && app->openDropdown != ExplorerDropdownKind::Sort) {
                app->setOpenDropdown(ExplorerDropdownKind::Sort);
            } else if (hit.action == ExplorerActionId::CmdViewMenu && app->openDropdown != ExplorerDropdownKind::View) {
                app->setOpenDropdown(ExplorerDropdownKind::View);
            } else if (hit.action == ExplorerActionId::CmdFilterMenu && app->openDropdown != ExplorerDropdownKind::Filter) {
                app->setOpenDropdown(ExplorerDropdownKind::Filter);
            } else if (hit.action == ExplorerActionId::CmdToolsMenu && app->openDropdown != ExplorerDropdownKind::Tools) {
                app->setOpenDropdown(ExplorerDropdownKind::Tools);
            }
        }
        if (hit.action != app->explorerState.hovered.action ||
            hit.index != app->explorerState.hovered.index ||
            hit.nodeId != app->explorerState.hovered.nodeId) {
            app->explorerState.hovered = hit;
            app->uiDirty = true;
            app->needsRender = true;
        }

        // Update cursor shape: pointing finger on clickable sidebar items, buttons, tabs, breadcrumbs, dropdown items, arrows, and tiles!
        platform::CursorShape desiredCursor = platform::CursorShape::Arrow;
        int hoveredThumbIdx = -1;
        if (hit.action == ExplorerActionId::NavSplitter) {
            desiredCursor = platform::CursorShape::ResizeEW;
        } else if (hit.action == ExplorerActionId::NavScrollbar ||
                   hit.action == ExplorerActionId::GridScrollbar ||
                   hit.action == ExplorerActionId::DropdownBackdrop ||
                   hit.action == ExplorerActionId::DropdownDismiss) {
            desiredCursor = platform::CursorShape::Arrow;
        } else if (hit.action == ExplorerActionId::GridArea) {
            hoveredThumbIdx = app->hitTestThumbnail(static_cast<int>(xpos), static_cast<int>(ypos));
            if (hoveredThumbIdx >= 0) {
                desiredCursor = platform::CursorShape::Hand;
            }
        } else if (hit.action != ExplorerActionId::None &&
                   hit.action != ExplorerActionId::CaptionDrag) {
            desiredCursor = platform::CursorShape::Hand;
        }
        app->updateVideoHoverTarget(hoveredThumbIdx);
        app->windowHost.setCursorShape(app->activeSlot, desiredCursor);
        return;
    }

    if (!app->panningImage) return;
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
    if (app == nullptr || app->modalActive || app->transferInProgress || window != app->activeWindow() || yoffset == 0.0) return;

    const bool ctrlHeld = platform::isControlKeyDown() ||
            glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
            glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS;

    if (app->thumbnailMode) {
        if (ctrlHeld) {
            app->pendingThumbScrollDelta = 0.0;
            app->pendingThumbSizeDelta += (yoffset > 0.0) ? 24 : -24;
            return;
        }
        double cx = 0.0, cy = 0.0;
        glfwGetCursorPos(window, &cx, &cy);
        if (app->explorerChromeVisible &&
            app->explorerRegions.navPane.valid() &&
            app->explorerRegions.navPane.contains(static_cast<float>(cx), static_cast<float>(cy))) {
            const float step = std::max(28.0f, app->explorerRegions.navRowHeight * 2.5f);
            const float next = std::clamp(
                    app->navScrollY - static_cast<float>(yoffset) * step,
                    0.0f, app->explorerRegions.navMaxScrollY);
            if (std::abs(next - app->navScrollY) > 0.25f) {
                app->navScrollY = next;
                app->uiDirty = true;
                app->needsRender = true;
            }
            return;
        }
        const int step = std::max(1, app->thumbLayout.cellSize + app->thumbLayout.thumbGap);
        app->pendingThumbScrollDelta -= yoffset * static_cast<double>(step) * 0.5;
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
        app->resizePendingPresent = true;
        app->needsRender = true;
        if (!app->shown) return;
        // Render synchronously on WM_SIZE (Windows coalesces mouse moves during SC_SIZE)
        // so the newly-sized SwapChain is already presented before DWM composites the frame.
        app->renderSlot(app->active());
        app->lastResizePresentTime = std::chrono::steady_clock::now();
    }
}

void onWindowRefresh(GLFWwindow* window) {
    if (auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window))) {
        if (app->suppressResizeRender || window != app->activeWindow() || !app->shown) return;
        int curW = 0, curH = 0;
        app->windowHost.getClientSize(app->activeSlot, curW, curH);
        // Avoid submitting a duplicate frame immediately after WM_SIZE already presented this size.
        if (!app->needsRender &&
            curW == app->lastPresentedWidth &&
            curH == app->lastPresentedHeight) {
            return;
        }
        app->renderSlot(app->active());
    }
}

void onDrop(GLFWwindow* window, const int pathCount, const char** paths) {
    if (pathCount <= 0 || paths == nullptr || paths[0] == nullptr) return;
    if (auto* app = static_cast<ViewerApp*>(glfwGetWindowUserPointer(window))) {
        if (app->transferInProgress) return;
        app->pendingDropPath = pathFromUtf8(paths[0]);
    }
}

bool tryFindDockTarget(
        ViewerApp& dragging,
        const int screenX, const int screenY,
        ViewerApp*& outTarget,
        int& outClientX, int& outClientY) {
    outTarget = nullptr;
    if (!dragging.thumbnailMode || dragging.explorerTabs.size() != 1 ||
        dragging.shared == nullptr || dragging.shared->windows.size() <= 1) {
        return false;
    }

    // Hysteresis: right after tearing a tab off its source window, require the pointer to leave
    // that source window's tab strip once before allowing it to snap right back into the same window.
    if (!dragging.tearOffLeftSourceTabBar && dragging.tearOffSourceWindow != nullptr) {
        ViewerApp* src = nullptr;
        for (const auto& wp : dragging.shared->windows) {
            if (wp.get() == dragging.tearOffSourceWindow && !wp->closeRequested) {
                src = wp.get();
                break;
            }
        }
        if (src == nullptr) {
            dragging.tearOffSourceWindow = nullptr;
            dragging.tearOffLeftSourceTabBar = true;
        } else {
            int sx = 0, sy = 0;
            if (!src->windowHost.screenToClient(src->activeSlot, screenX, screenY, sx, sy)) {
                dragging.tearOffLeftSourceTabBar = true;
            } else {
                const float dpi = std::max(1.0f, src->explorerRegions.dpiScale);
                const UiRect& tb = src->explorerRegions.titleBar;
                const bool stillNearSrcBar = tb.valid() &&
                        sx >= tb.x0 - std::round(14.0f * dpi) &&
                        sx <= tb.x1 + std::round(14.0f * dpi) &&
                        sy >= tb.y0 - std::round(14.0f * dpi) &&
                        sy <= tb.y1 + std::round(18.0f * dpi);
                if (!stillNearSrcBar) {
                    dragging.tearOffLeftSourceTabBar = true;
                }
            }
        }
    }

    std::vector<ViewerApp*> candApps;
    std::vector<const platform::WindowHost*> candHosts;
    candApps.reserve(dragging.shared->windows.size());
    candHosts.reserve(dragging.shared->windows.size());
    for (const auto& wp : dragging.shared->windows) {
        if (!wp || wp.get() == &dragging || wp->closeRequested || !wp->shown) continue;
        if (!wp->thumbnailMode || !wp->explorerChromeVisible || wp->modalActive) continue;
        if (!wp->explorerRegions.titleBar.valid()) continue;
        candApps.push_back(wp.get());
        candHosts.push_back(&wp->windowHost);
    }
    if (candHosts.empty()) return false;

    const int topIdx = platform::WindowHost::findTopmostHostAtPoint(
            candHosts, &dragging.windowHost, screenX, screenY);
    if (topIdx < 0 || static_cast<size_t>(topIdx) >= candApps.size()) return false;

    ViewerApp* target = candApps[static_cast<size_t>(topIdx)];
    if (target == dragging.tearOffSourceWindow && !dragging.tearOffLeftSourceTabBar) {
        return false;
    }

    int tx = 0, ty = 0;
    if (!target->windowHost.screenToClient(target->activeSlot, screenX, screenY, tx, ty)) {
        return false;
    }
    const float dpi = std::max(1.0f, target->explorerRegions.dpiScale);
    const UiRect& tb = target->explorerRegions.titleBar;
    const float rightLimit = target->explorerRegions.btnMinimize.valid()
            ? target->explorerRegions.btnMinimize.x0
            : tb.x1;
    const bool inTabDropBox =
            tx >= tb.x0 && tx <= rightLimit &&
            ty >= tb.y0 - std::round(4.0f * dpi) &&
            ty <= tb.y1 + std::round(8.0f * dpi);
    if (!inTabDropBox) return false;

    outTarget = target;
    outClientX = tx;
    outClientY = ty;
    return true;
}

void dockWindowIntoTarget(SharedRuntime& shared, PendingDock&& req) {
    ViewerApp* src = nullptr;
    ViewerApp* target = nullptr;
    for (const auto& wp : shared.windows) {
        if (wp.get() == req.source && !wp->closeRequested) src = wp.get();
        if (wp.get() == req.target && !wp->closeRequested) target = wp.get();
    }
    if (src == nullptr || target == nullptr || src == target) return;
    if (!src->thumbnailMode || !target->thumbnailMode || src->explorerTabs.size() != 1) return;

    src->syncActiveTabState(src->activeFolderPath());
    target->syncActiveTabState(target->activeFolderPath());

    // Find the exact tab insertion index based on the cursor's X position in the target tab bar.
    size_t insertIdx = target->explorerTabs.size();
    for (size_t i = 0; i < target->explorerRegions.tabRects.size() && i < target->explorerTabs.size(); i++) {
        const UiRect& tr = target->explorerRegions.tabRects[i];
        if (static_cast<float>(req.targetClientX) < (tr.x0 + tr.x1) * 0.5f) {
            insertIdx = i;
            break;
        }
    }

    const ExplorerTab movingTab = src->explorerTabs[0];
    target->explorerTabs.insert(
            target->explorerTabs.begin() + static_cast<std::ptrdiff_t>(insertIdx),
            movingTab);
    target->activeTabIndex = insertIdx;

    // 0ms GPU thumbnail transfer from the docked window straight into the target window!
    if (src->thumbArrayTexture != nullptr && target->thumbArrayTexture != nullptr &&
        src->thumbMaterialInstance != nullptr && target->thumbMaterialInstance != nullptr) {
        std::swap(target->thumbArrayTexture, src->thumbArrayTexture);
        const filament::TextureSampler sampler = thumbArraySampler();
        target->thumbMaterialInstance->setParameter("thumbs", target->thumbArrayTexture, sampler);
        src->thumbMaterialInstance->setParameter("thumbs", src->thumbArrayTexture, sampler);

        target->thumbFolderGen++;
        target->thumbFiles = std::move(src->thumbFiles);
        target->thumbFilenamesUtf8 = std::move(src->thumbFilenamesUtf8);
        target->thumbDirCount = src->thumbDirCount;
        target->thumbSelected = src->thumbSelected;
        target->thumbScrollY = src->thumbScrollY;
        target->thumbGpuSlots = src->thumbGpuSlots;
        for (auto& gs : target->thumbGpuSlots) {
            if (gs.occupied) gs.folderGeneration = target->thumbFolderGen;
        }
        target->thumbFileToSlot = std::move(src->thumbFileToSlot);
        target->thumbFailedIndices = std::move(src->thumbFailedIndices);
        target->thumbLruTick = src->thumbLruTick;

        src->thumbGpuSlots = {};
        src->thumbFileToSlot.clear();
        src->thumbFailedIndices.clear();
    }

    target->pendingAsyncTabReload = false;
    target->folderIndex.setDirectory(movingTab.directory);
    target->folderWatcher.watch(movingTab.directory);
    target->thumbCache.setFolder(target->thumbFolderGen, target->thumbFiles);
    target->updateWindowTitle(movingTab.directory);

    // Hide the merged source window immediately and mark it to close cleanly this tick.
    src->tearOffDragActive = false;
    src->tabDragging = false;
    src->windowHost.setMouseCapture(src->activeSlot, false);
    src->windowHost.hideAllSlots();
    src->closeRequested = true;

    // Bring target window to front and present the newly snapped-in tab atomically.
    target->windowHost.focusSlot(target->activeSlot);
    target->explorerFocused = true;
    const int fbW = target->active().viewportWidth;
    const int fbH = target->active().viewportHeight;
    target->updateSlotLayout(target->active(), fbW, fbH);
    target->renderSlot(target->active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);

    // If the user is still holding the mouse button down, seamlessly continue dragging the tab
    // inside the target tab bar so they can slide it left/right or pull it right back out!
    if (req.continueDragging && platform::isPrimaryMouseButtonDown() &&
        insertIdx < target->explorerRegions.tabRects.size()) {
        const UiRect& tabR = target->explorerRegions.tabRects[insertIdx];
        // Reset drag origin to the live cursor position right as it locks in, and require
        // extra travel (~28dip) before popping back out so hand momentum doesn't immediately re-tear.
        int anchorX = req.targetClientX;
        int anchorY = req.targetClientY;
        int screenX = 0, screenY = 0;
        if (platform::cursorScreenPos(screenX, screenY)) {
            target->windowHost.screenToClient(target->activeSlot, screenX, screenY, anchorX, anchorY);
        }
        target->tabDragging = true;
        target->tabDragIndex = insertIdx;
        target->tabDragStartX = static_cast<float>(anchorX);
        target->tabDragStartY = static_cast<float>(anchorY);
        target->tabDragGrabOffsetX = std::clamp(
                static_cast<float>(anchorX) - tabR.x0, 16.0f, 180.0f);
        target->tabDragOffsetX = 0.0f;
        target->tabDragDetachThresholdDip = 28.0f;
        target->windowHost.setMouseCapture(target->activeSlot, true);
    }
    log("Docked window into target tab bar at index " + std::to_string(insertIdx));
}

std::unique_ptr<ViewerApp> createWindowApp(
        SharedRuntime& shared,
        const WindowRect& initialRect,
        const AppSettings& savedSettings,
        const bool launchedIntoExplorer) {
    auto appPtr = std::make_unique<ViewerApp>();
    ViewerApp& app = *appPtr;
    app.shared = &shared;
    app.engine = shared.engine;
    app.slots[0].index = 0;
    app.slots[1].index = 1;

    app.thumbLayout.cellSize = std::clamp(savedSettings.thumbCellSize, 96, 512);
    app.folderIndex.setSortOrder(savedSettings.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified);
    app.viewSizeMode = (savedSettings.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
            : (savedSettings.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
    app.blackBackground = savedSettings.blackBackground;
    app.slideshowIntervalMs = savedSettings.slideshowIntervalMs;
    app.slideshowShuffle = savedSettings.slideshowShuffle;
    app.hudPinned = savedSettings.hudPinned;
    app.explorerChromeVisible = savedSettings.explorerChromeVisible;
    app.thumbCaptionsVisible = savedSettings.thumbCaptionsVisible;
    app.thumbGalleryMode = savedSettings.thumbGalleryMode;
    app.navPaneWidthDip = std::clamp(savedSettings.navPaneWidthDip, 140, 520);
    app.launchedIntoExplorer = launchedIntoExplorer;
    app.explorerTheme = ExplorerTheme::fromWindowsSystem();

    platform::WindowHostCallbacks hostCallbacks;
    hostCallbacks.isMonitorBackdropActive = [&app]() { return app.useMonitorBackdropWindow(); };
    hostCallbacks.isThumbnailMode = [&app]() { return app.thumbnailMode || app.modalActive; };
    hostCallbacks.isImageZoomed = [&app]() { return app.isImageZoomed(); };
    hostCallbacks.isTransferInProgress = [&app]() { return app.transferInProgress; };
    hostCallbacks.hitTestThumbnail = [&app](const int x, const int y) { return app.hitTestThumbnail(x, y); };
    hostCallbacks.hitTestExplorerChrome = [&app](const int x, const int y) {
        if (app.modalActive) return platform::ChromeHit::Client;
        return hitTestExplorerWindowChrome(app.explorerRegions, app.explorerState,
                static_cast<float>(x), static_cast<float>(y));
    };
    hostCallbacks.onCloseRequested = [&app]() { app.closeRequested = true; };
    hostCallbacks.onContextMenuRequested = [&app](const int sx, const int sy) {
        if (app.modalActive) return;
        app.pendingContextMenu = true;
        app.pendingContextMenuX = sx;
        app.pendingContextMenuY = sy;
    };
    hostCallbacks.onParentFolderRequested = [&app]() {
        if (app.thumbnailMode) app.navBackRequested = true;
        else app.parentFolderRequested = true;
    };
    hostCallbacks.onForwardNavRequested = [&app]() { app.navForwardRequested = true; };
    hostCallbacks.onNeedRender = [&app]() { app.needsRender = true; };
    hostCallbacks.onDisplayChanged = [&app]() { app.displayChangedRequested = true; };
    hostCallbacks.onThemeChanged = [&app]() { app.themeChangedRequested = true; };
    hostCallbacks.onFocusChanged = [&app](const bool focused) {
        app.explorerFocused = focused;
        if (!focused) {
            app.pendingDoubleClickOpen = false;
            app.closeDropdown();
        }
        app.uiDirty = true;
        app.needsRender = true;
    };
    hostCallbacks.onCaptionDoubleClick = [&app]() { app.toggleMaximizeRequested = true; };
    hostCallbacks.onLiveResizeTick = [&app](const bool isFinal) {
        if (app.suppressResizeRender || !app.shown) return;
        int curW = 0, curH = 0;
        app.windowHost.getClientSize(app.activeSlot, curW, curH);
        if (curW <= 0 || curH <= 0) return;
        const bool sizeChanged = (curW != app.lastPresentedWidth || curH != app.lastPresentedHeight);
        if (app.resizePendingPresent || sizeChanged || (isFinal && app.needsRender)) {
            app.renderSlot(app.active(), /*waitForPresent=*/isFinal);
            app.lastResizePresentTime = std::chrono::steady_clock::now();
        }
        // If a 1-tab window was dragged by its empty titlebar and dropped onto another window's
        // tab strip, snap it in as a tab!
        if (isFinal && app.thumbnailMode && app.explorerTabs.size() == 1 &&
            app.shared != nullptr && app.shared->windows.size() > 1) {
            int cx = 0, cy = 0;
            ViewerApp* target = nullptr;
            int tx = 0, ty = 0;
            if (platform::cursorScreenPos(cx, cy) &&
                tryFindDockTarget(app, cx, cy, target, tx, ty)) {
                app.shared->pendingDock = PendingDock{&app, target, tx, ty, /*continueDragging=*/false};
            }
        }
    };
    app.windowHost.initOwner(initialRect, std::move(hostCallbacks));

    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_TRUE);
    glfwWindowHint(GLFW_SCALE_TO_MONITOR, GLFW_FALSE);

    for (WindowSlot& slot : app.slots) {
        slot.window = glfwCreateWindow(initialRect.width, initialRect.height, "epsydo", nullptr, nullptr);
        if (slot.window == nullptr) {
            app.destroy();
            throw std::runtime_error("Window could not be created");
        }
        glfwSetWindowPos(slot.window, initialRect.x, initialRect.y);
        glfwSetWindowSizeLimits(slot.window, MIN_WINDOW_SIZE, MIN_WINDOW_SIZE, GLFW_DONT_CARE, GLFW_DONT_CARE);
        glfwSetWindowUserPointer(slot.window, &app);
        glfwSetKeyCallback(slot.window, [](GLFWwindow* w, int k, int s, int a, int m) {
            try { onKey(w, k, s, a, m); }
            catch (const std::exception& e) { logError(std::string("onKey exception: ") + e.what()); }
            catch (...) { logError("onKey unknown exception"); }
        });
        glfwSetCharCallback(slot.window, [](GLFWwindow* w, unsigned int cp) {
            try { onChar(w, cp); }
            catch (const std::exception& e) { logError(std::string("onChar exception: ") + e.what()); }
            catch (...) { logError("onChar unknown exception"); }
        });
        glfwSetMouseButtonCallback(slot.window, [](GLFWwindow* w, int b, int a, int m) {
            try { onMouseButton(w, b, a, m); }
            catch (const std::exception& e) { logError(std::string("onMouseButton exception: ") + e.what()); }
            catch (...) { logError("onMouseButton unknown exception"); }
        });
        glfwSetCursorPosCallback(slot.window, [](GLFWwindow* w, double x, double y) {
            try { onCursorPos(w, x, y); }
            catch (const std::exception& e) { logError(std::string("onCursorPos exception: ") + e.what()); }
            catch (...) { logError("onCursorPos unknown exception"); }
        });
        glfwSetCursorEnterCallback(slot.window, [](GLFWwindow* w, int entered) {
            try {
                if (entered == GLFW_FALSE) {
                    if (auto* a = static_cast<ViewerApp*>(glfwGetWindowUserPointer(w)); a != nullptr) {
                        a->stopVideoPreview();
                    }
                }
            } catch (...) {}
        });
        glfwSetScrollCallback(slot.window, [](GLFWwindow* w, double x, double y) {
            try { onScroll(w, x, y); }
            catch (const std::exception& e) { logError(std::string("onScroll exception: ") + e.what()); }
            catch (...) { logError("onScroll unknown exception"); }
        });
        glfwSetFramebufferSizeCallback(slot.window, [](GLFWwindow* w, int fw, int fh) {
            try { onFramebufferSize(w, fw, fh); }
            catch (const std::exception& e) { logError(std::string("onFramebufferSize exception: ") + e.what()); }
            catch (...) { logError("onFramebufferSize unknown exception"); }
        });
        glfwSetWindowRefreshCallback(slot.window, [](GLFWwindow* w) {
            try { onWindowRefresh(w); }
            catch (const std::exception& e) { logError(std::string("onWindowRefresh exception: ") + e.what()); }
            catch (...) { logError("onWindowRefresh unknown exception"); }
        });
        glfwSetDropCallback(slot.window, [](GLFWwindow* w, int count, const char** paths) {
            try { onDrop(w, count, paths); }
            catch (const std::exception& e) { logError(std::string("onDrop exception: ") + e.what()); }
            catch (...) { logError("onDrop unknown exception"); }
        });
        app.windowHost.attachSlot(slot.index, slot.window);
    }

    app.scene = app.engine->createScene();
    app.cameraEntity = utils::EntityManager::get().create();
    app.camera = app.engine->createCamera(app.cameraEntity);
    app.camera->setProjection(filament::Camera::Projection::ORTHO, -1.0, 1.0, -1.0, 1.0, -1.0, 1.0);

    filament::Renderer::ClearOptions clear;
    clear.clearColor = {CLEAR_SRGB, CLEAR_SRGB, CLEAR_SRGB, 1.0f};
    clear.clear = true;

    filament::Renderer::DisplayInfo displayInfo;
    displayInfo.refreshRate = 0.0f;  // Let Vulkan FIFO handle VSync; don't drop live resize frames.

    for (WindowSlot& slot : app.slots) {
        slot.swapChain = app.engine->createSwapChain(app.windowHost.nativeSwapChainHandle(slot.window));
        app.windowHost.getClientSize(slot.index, slot.swapChainWidth, slot.swapChainHeight);
        slot.renderer = app.engine->createRenderer();
        slot.renderer->setDisplayInfo(displayInfo);
        slot.renderer->setClearOptions(clear);
        slot.view = app.engine->createView();
        slot.view->setScene(app.scene);
        slot.view->setCamera(app.camera);
        slot.view->setPostProcessingEnabled(false);
        slot.view->setShadowingEnabled(false);
    }

    app.materialInstance = shared.imageMaterial->createInstance();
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

    app.starMaterialInstance = shared.starMaterial->createInstance();
    app.starEntity = utils::EntityManager::get().create();

    app.hudMaterialInstance = shared.hudMaterial->createInstance();
    app.hudMaterialInstance->setParameter("opacity", 1.0f);
    app.hudEntity = utils::EntityManager::get().create();
    app.favorites.load();
    app.prefetcher.start(app.folderIndex);
    return appPtr;
}

void spawnTornOffWindow(SharedRuntime& shared, PendingTearOff&& req) {
    const auto t0 = std::chrono::steady_clock::now();
    AppSettings s;
    s.thumbCellSize = req.thumbCellSize;
    s.navPaneWidthDip = req.navPaneWidthDip;
    s.explorerChromeVisible = req.chromeVisible;
    s.thumbCaptionsVisible = req.captionsVisible;
    s.thumbGalleryMode = req.galleryMode;
    s.sortOrder = (req.sortOrder == FolderSortOrder::Name) ? 1 : 0;

    int curX = 0, curY = 0;
    WindowRect initialRect = req.rect;
    if (platform::cursorScreenPos(curX, curY)) {
        initialRect.x = curX - req.grabX;
        initialRect.y = curY - req.grabY;
    }

    const bool reusedSpare = (shared.spareWindow != nullptr);
    std::unique_ptr<ViewerApp> winPtr;
    if (reusedSpare) {
        winPtr = std::move(shared.spareWindow);
        ViewerApp& w = *winPtr;
        w.thumbLayout.cellSize = std::clamp(s.thumbCellSize, 96, 512);
        w.navPaneWidthDip = std::clamp(s.navPaneWidthDip, 140, 520);
        w.explorerChromeVisible = s.explorerChromeVisible;
        w.thumbCaptionsVisible = s.thumbCaptionsVisible;
        w.thumbGalleryMode = s.thumbGalleryMode;
        w.folderIndex.setSortOrder(req.sortOrder);
        if (req.source != nullptr) {
            w.explorerTheme = req.source->explorerTheme;
        }
        int curW = 0, curH = 0;
        w.windowHost.getClientSize(w.activeSlot, curW, curH);
        if (curW != initialRect.width || curH != initialRect.height) {
            w.windowHost.moveAndResizeSlot(w.activeSlot, initialRect, /*isHidden=*/true, w.suppressResizeRender);
        } else {
            w.windowHost.setSlotPosition(w.activeSlot, initialRect.x, initialRect.y);
        }
    } else {
        winPtr = createWindowApp(shared, initialRect, s, /*launchedIntoExplorer=*/true);
        winPtr->ensureThumbResourcesInitialized();
        winPtr->ensureUiResourcesInitialized();
    }
    const auto t1 = std::chrono::steady_clock::now();
    ViewerApp& win = *winPtr;
    win.thumbnailMode = true;
    win.applyBackgroundClearColors();

    // Transfer the torn-off tab's full state (history, scroll, selection) to the new window.
    win.explorerTabs.clear();
    win.explorerTabs.push_back(req.tab);
    win.activeTabIndex = 0;
    win.thumbFolderGen = 1;

    // Fast path: if the source window currently has this exact tab active, swap its already-uploaded
    // GPU thumbArrayTexture directly into the new window — 0ms thumbnail decode!
    bool transferredGpuThumbs = false;
    ViewerApp* src = req.source;
    if (src != nullptr && src->thumbnailMode && src->thumbArrayTexture != nullptr &&
        src->activeTabIndex == req.tabIndex && src->thumbMaterialInstance != nullptr) {
        std::swap(win.thumbArrayTexture, src->thumbArrayTexture);
        const filament::TextureSampler sampler = thumbArraySampler();
        win.thumbMaterialInstance->setParameter("thumbs", win.thumbArrayTexture, sampler);
        src->thumbMaterialInstance->setParameter("thumbs", src->thumbArrayTexture, sampler);

        win.thumbFiles = src->thumbFiles;
        win.thumbFilenamesUtf8 = src->thumbFilenamesUtf8;
        win.thumbDirCount = src->thumbDirCount;
        win.thumbSelected = src->thumbSelected;
        win.thumbScrollY = src->thumbScrollY;
        win.thumbGpuSlots = src->thumbGpuSlots;
        for (auto& gs : win.thumbGpuSlots) {
            if (gs.occupied) gs.folderGeneration = win.thumbFolderGen;
        }
        win.thumbFileToSlot = src->thumbFileToSlot;
        win.thumbFailedIndices = src->thumbFailedIndices;
        win.thumbLruTick = src->thumbLruTick;

        src->thumbGpuSlots = {};
        src->thumbFileToSlot.clear();
        src->thumbFailedIndices.clear();
        transferredGpuThumbs = true;
    }

    win.folderIndex.setDirectory(req.tab.directory);
    win.folderWatcher.watch(req.tab.directory);
    if (!transferredGpuThumbs) {
        win.syncThumbFilesFromFolderIndex(
                req.tab.selectedPath.empty() ? std::nullopt : std::optional<std::filesystem::path>(req.tab.selectedPath),
                0);
        win.thumbScrollY = req.tab.scrollY;
    }
    win.thumbCache.setFolder(win.thumbFolderGen, win.thumbFiles);
    win.updateWindowTitle(req.tab.directory);
    win.prepareExplorerStateAndRegions(initialRect.width, initialRect.height);
    if (!transferredGpuThumbs) {
        win.preloadVisibleThumbsBeforePresent(initialRect.width, initialRect.height, 80);
    }
    win.updateSlotLayout(win.active(), initialRect.width, initialRect.height);
    win.setSceneMode(true);

    if (platform::cursorScreenPos(curX, curY)) {
        const int nx = curX - req.grabX;
        const int ny = curY - req.grabY;
        win.windowHost.setSlotPosition(win.activeSlot, nx, ny);
        win.tearOffLastWinX = nx;
        win.tearOffLastWinY = ny;
    }
    if (platform::isPrimaryMouseButtonDown()) {
        win.tearOffDragActive = true;
        win.tearOffDragGrabX = req.grabX;
        win.tearOffDragGrabY = req.grabY;
        win.tearOffSourceWindow = src;
        win.tearOffLeftSourceTabBar = false;
    }
    // Reveal + UpdateWindow FIRST, then present directly into the visible HWND so Windows DWM
    // latches the full rendered frame immediately (never a hollow border until mouse release).
    win.windowHost.revealFirstWindow(win.activeSlot);
    win.shown = true;
    win.renderSlot(win.active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
    win.needsRender = true;
    const auto t2 = std::chrono::steady_clock::now();
    win.resetCursorIdle(false);
    shared.windows.push_back(std::move(winPtr));

    // Remove the torn-off tab from the source window NON-BLOCKINGLY: kick off background folder
    // indexing for the remaining tab and redraw its tab bar immediately so the new window's
    // live drag never stalls waiting on disk I/O.
    if (src != nullptr && req.tabIndex < src->explorerTabs.size() && src->explorerTabs.size() > 1) {
        const bool closingActive = (req.tabIndex == src->activeTabIndex);
        src->explorerTabs.erase(src->explorerTabs.begin() + static_cast<std::ptrdiff_t>(req.tabIndex));
        if (src->activeTabIndex >= src->explorerTabs.size()) {
            src->activeTabIndex = src->explorerTabs.size() - 1;
        } else if (req.tabIndex < src->activeTabIndex) {
            src->activeTabIndex--;
        }
        if (closingActive) {
            const ExplorerTab& nextTab = src->explorerTabs[src->activeTabIndex];
            src->folderIndex.setDirectory(nextTab.directory);
            src->folderWatcher.watch(nextTab.directory);
            src->pendingAsyncTabReload = true;
            src->pendingAsyncTabFocus = nextTab.selectedPath.empty()
                    ? std::nullopt
                    : std::optional<std::filesystem::path>(nextTab.selectedPath);
            src->pendingAsyncTabScrollY = nextTab.scrollY;
            src->thumbFiles.clear();
            src->thumbFilenamesUtf8.clear();
            src->thumbGridDirty = true;
        }
        src->uiDirty = true;
        src->needsRender = true;
    }

    const auto msCreate = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    const auto msRender = std::chrono::duration_cast<std::chrono::milliseconds>(t2 - t1).count();
    const auto msTotal = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
    log("Tear-off window spawned in " + std::to_string(msTotal) + "ms (create=" +
            std::to_string(msCreate) + "ms, setup+render=" + std::to_string(msRender) +
            "ms, spare=" + std::to_string(reusedSpare ? 1 : 0) +
            ", gpuTransfer=" + std::to_string(transferredGpuThumbs ? 1 : 0) + ")");
}

void spawnImageViewerWindow(SharedRuntime& shared, PendingOpenImage&& req) {
    const auto t0 = std::chrono::steady_clock::now();
    LoadedImage img = decodeImageFile(req.imagePath, /*decodeAnimation=*/true);
    if (img.pixels == nullptr || img.width <= 0 || img.height <= 0) {
        if (req.source != nullptr) {
            req.source->showToast("Open Failed",
                    "Could not decode " + utf8FromPath(req.imagePath.filename()),
                    ModalTone::Danger, 2800);
        }
        return;
    }

    const AppSettings saved = SettingsStore::loadForFolder(req.imagePath.parent_path());
    AppSettings s = saved;
    s.sortOrder = (req.sortOrder == FolderSortOrder::Name) ? 1 : 0;
    s.thumbCellSize = req.thumbCellSize;
    s.navPaneWidthDip = req.navPaneWidthDip;
    s.explorerChromeVisible = req.chromeVisible;
    s.thumbCaptionsVisible = req.captionsVisible;
    s.thumbGalleryMode = req.galleryMode;

    const ViewSizeMode vMode = (saved.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
            : (saved.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
    const bool useFsBackdrop = (vMode == ViewSizeMode::Fullscreen || saved.blackBackground);
    const MonitorBounds mon = (req.monitor.width > 0 && req.monitor.height > 0)
            ? req.monitor
            : MonitorBounds{0, 0, DEFAULT_WINDOW_WIDTH, DEFAULT_WINDOW_HEIGHT};
    const WindowRect initialRect = useFsBackdrop
            ? WindowRect{mon.x, mon.y, mon.width, mon.height + WINDOW_ROWS_BELOW_MONITOR}
            : windowRectForImage(img.width, img.height, mon, vMode);

    // Always create a clean, lightweight Image View window at the exact target rect
    // (never consume shared.spareWindow, which carries a 268 MB thumbnail GPU texture array).
    std::unique_ptr<ViewerApp> winPtr = createWindowApp(shared, initialRect, s, /*launchedIntoExplorer=*/false);

    ViewerApp& app = *winPtr;
    app.parentWindow = req.source;
    app.fullscreen = (vMode == ViewSizeMode::Fullscreen);
    if (app.fullscreen || app.blackBackground) {
        app.fullscreenMonitor = mon;
    }
    app.currentFilePath = resolveFullPath(req.imagePath);
    app.uploadDecodedImage(img, utf8FromPath(req.imagePath), false);
    app.setSceneMode(false);
    if (app.fullscreen && !app.blackBackground) {
        app.windowHost.applyClipRegion(app.activeSlot, app.fittedImageRectInMonitor(), false);
    }
    app.updateWindowTitle(app.currentFilePath);
    app.folderIndex.setCurrentFile(app.currentFilePath);
    app.folderWatcher.watch(app.currentFilePath.parent_path());
    app.prefetcher.requestNeighbors();
    app.updateSlotLayout(app.active(), initialRect.width, initialRect.height);
    // Populate the swapchain before revealing so there is zero blank flash, then reveal +
    // raise to top, then present once more directly into the visible HWND so Windows DWM
    // unconditionally latches the live Vulkan frame immediately on top of Explorer.
    app.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
    app.windowHost.revealFirstWindow(app.activeSlot);
    app.shown = true;
    app.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/false);
    app.windowHost.focusSlot(app.activeSlot);
    app.resetCursorIdle(false);
    shared.windows.push_back(std::move(winPtr));
    const auto msTotal = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
    log("Opened image viewer window over Explorer in " + std::to_string(msTotal) +
            "ms: " + utf8FromPath(req.imagePath));
}

void tickWindowApp(ViewerApp& app) {
    if (std::exchange(app.pendingContextMenu, false)) {
        app.showContextMenu(app.pendingContextMenuX, app.pendingContextMenuY);
    }
    if (std::exchange(app.copyImageRequested, false)) {
        const std::filesystem::path imgPath = app.activeContextFilePath();
        const std::filesystem::path itemPath = app.activeContextPath();
        if (!imgPath.empty()) {
            if (copyImageToClipboard(app.activeWindow(), imgPath)) {
                app.showToast("Copied Image", utf8FromPath(imgPath.filename()), ModalTone::Positive, 2000);
            }
        } else if (!itemPath.empty()) {
            const std::string fname = utf8FromPath(resolveFullPath(itemPath).filename());
            if (platform::copyTextToClipboard(app.activeWindow(), fname)) {
                app.showToast("Copied Filename", fname, ModalTone::Positive, 2000);
            }
        }
    }
    if (std::exchange(app.copyPathRequested, false)) {
        const std::filesystem::path itemPath = app.activeContextPath();
        if (!itemPath.empty()) {
            const std::string full = utf8FromPath(resolveFullPath(itemPath));
            if (platform::copyTextToClipboard(app.activeWindow(), full)) {
                app.showToast("Copied Path", utf8FromPath(resolveFullPath(itemPath).filename()), ModalTone::Positive, 2000);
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
    if (app.pendingAsyncTabReload && app.folderIndex.isReady()) {
        app.pendingAsyncTabReload = false;
        const auto focus = std::exchange(app.pendingAsyncTabFocus, std::nullopt);
        const auto scrollY = std::exchange(app.pendingAsyncTabScrollY, std::nullopt);
        app.syncThumbFilesFromFolderIndex(focus, 0);
        const int fbW = app.active().viewportWidth;
        const int fbH = app.active().viewportHeight;
        app.prepareExplorerStateAndRegions(fbW, fbH);
        if (scrollY.has_value()) {
            const ThumbGridMetrics gm = app.computeThumbMetrics(fbW, fbH);
            app.thumbScrollY = std::clamp(*scrollY, 0.0, gm.maxScrollY);
        } else {
            app.thumbScrollY = 0.0;
            app.ensureSelectedThumbVisible(fbW, fbH);
        }
        app.updateWindowTitle(app.activeFolderPath());
        app.thumbQueueDirty = true;
        app.thumbGridDirty = true;
        app.uiDirty = true;
        app.needsRender = true;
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
    if (std::exchange(app.themeChangedRequested, false)) {
        app.refreshSystemTheme();
    }
    if (std::exchange(app.toggleMaximizeRequested, false)) {
        app.toggleExplorerMaximize();
    }
    if (std::exchange(app.toggleExplorerChromeRequested, false)) {
        app.toggleExplorerChrome();
    }
    if (std::exchange(app.toggleCaptionsRequested, false)) {
        app.toggleThumbCaptions();
    }
    if (std::exchange(app.toggleGalleryModeRequested, false)) {
        app.setThumbGalleryMode(!app.thumbGalleryMode);
    }
    if (std::exchange(app.newTabRequested, false)) {
        app.openNewExplorerTab(platform::userHomeDir());
    }
    if (std::exchange(app.closeTabRequested, false)) {
        app.closeExplorerTab(app.activeTabIndex);
    }
    if (const int tabDelta = std::exchange(app.cycleTabDelta, 0); tabDelta != 0 && app.explorerTabs.size() > 1) {
        const ptrdiff_t n = static_cast<ptrdiff_t>(app.explorerTabs.size());
        ptrdiff_t next = (static_cast<ptrdiff_t>(app.activeTabIndex) + tabDelta) % n;
        if (next < 0) next += n;
        app.switchExplorerTab(static_cast<size_t>(next));
    }
    if (std::exchange(app.navBackRequested, false)) {
        app.navigateBackInTab();
    }
    if (std::exchange(app.navForwardRequested, false)) {
        app.navigateForwardInTab();
    }
    if (std::exchange(app.refreshFolderRequested, false)) {
        if (!app.activeFolderPath().empty()) {
            for (const auto& [idx, slotIdx] : app.thumbFileToSlot) {
                app.thumbGpuSlots[slotIdx].occupied = false;
                app.thumbGpuSlots[slotIdx].pathKey.clear();
            }
            app.thumbFileToSlot.clear();
            app.thumbFailedIndices.clear();
            app.navigateThumbnailDirectory(app.activeFolderPath(), std::nullopt, false);
            app.showToast("Refreshed", "Folder contents reloaded", ModalTone::Positive);
        }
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
    if (app.pendingAsyncTabReload && app.folderIndex.isReady()) {
        app.pendingAsyncTabReload = false;
        const auto focus = std::exchange(app.pendingAsyncTabFocus, std::nullopt);
        const auto scrollY = std::exchange(app.pendingAsyncTabScrollY, std::nullopt);
        app.syncThumbFilesFromFolderIndex(focus, 0);
        const int fbW = app.active().viewportWidth;
        const int fbH = app.active().viewportHeight;
        app.prepareExplorerStateAndRegions(fbW, fbH);
        if (scrollY.has_value()) {
            const ThumbGridMetrics gm = app.computeThumbMetrics(fbW, fbH);
            app.thumbScrollY = std::clamp(*scrollY, 0.0, gm.maxScrollY);
        } else {
            app.thumbScrollY = 0.0;
            app.ensureSelectedThumbVisible(fbW, fbH);
        }
        app.updateWindowTitle(app.activeFolderPath());
        app.thumbQueueDirty = true;
        app.thumbGridDirty = true;
        app.uiDirty = true;
        app.needsRender = true;
    }
    if (app.thumbnailMode) {
        app.handleThumbNavigation();
        if (app.pollAndUploadCompletedThumbs()) {
            app.thumbGridDirty = true;
            app.needsRender = true;
        }
        app.tickVideoPreview();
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
    if (app.tabDragging && !platform::isPrimaryMouseButtonDown()) {
        app.cancelTabDrag();
    }
    if (app.tearOffDragActive) {
        if (!platform::isPrimaryMouseButtonDown()) {
            app.tearOffDragActive = false;
            app.tearOffSourceWindow = nullptr;
            app.tearOffLeftSourceTabBar = true;
        } else {
            int cx = 0, cy = 0;
            if (platform::cursorScreenPos(cx, cy)) {
                ViewerApp* dockTarget = nullptr;
                int tx = 0, ty = 0;
                if (tryFindDockTarget(app, cx, cy, dockTarget, tx, ty)) {
                    app.tearOffDragActive = false;
                    app.shared->pendingDock = PendingDock{&app, dockTarget, tx, ty, /*continueDragging=*/true};
                } else {
                    const int nx = cx - app.tearOffDragGrabX;
                    const int ny = cy - app.tearOffDragGrabY;
                    if (nx != app.tearOffLastWinX || ny != app.tearOffLastWinY) {
                        app.windowHost.setSlotPosition(app.activeSlot, nx, ny);
                        app.tearOffLastWinX = nx;
                        app.tearOffLastWinY = ny;
                    }
                }
            }
        }
    }
    app.updateCursorAutoHide();
    app.tickToastTimer();
    if (app.needsRender) {
        app.renderSlot(app.active());
    }
}

void run(StartupTarget target) {
    glfwSetErrorCallback(onGlfwError);
    if (!glfwInit()) throw std::runtime_error("GLFW could not be started");
    log("GLFW initialized");

    SharedRuntime shared;
    try {
        shared.initEngineAndMaterials();
        const std::filesystem::path startupDir = target.isDirectory ? target.path : target.path.parent_path();
        const AppSettings savedSettings = SettingsStore::loadForFolder(startupDir);
        const ThumbLayout initLayout{std::clamp(savedSettings.thumbCellSize, 96, 512)};
        const ViewSizeMode initViewMode = (savedSettings.viewSizeMode == 1) ? ViewSizeMode::Fullscreen
                : (savedSettings.viewSizeMode == 2 ? ViewSizeMode::Actual : ViewSizeMode::Fit80);
        log("Settings loaded: view_mode=" + std::to_string(savedSettings.viewSizeMode)
                + ", sort=" + std::to_string(savedSettings.sortOrder)
                + ", thumb_size=" + std::to_string(initLayout.cellSize)
                + ", black_bg=" + std::to_string(savedSettings.blackBackground ? 1 : 0)
                + ", explorer_chrome=" + std::to_string(savedSettings.explorerChromeVisible ? 1 : 0));

        // Open on whichever monitor currently holds the mouse cursor!
        const platform::Rect cursorMonRect = platform::monitorBoundsAtCursor();
        const platform::Rect cursorWorkRect = platform::monitorWorkAreaAtCursor();
        const MonitorBounds launchMonitor{
            cursorMonRect.x, cursorMonRect.y, cursorMonRect.width, cursorMonRect.height
        };
        const MonitorBounds launchWorkArea{
            cursorWorkRect.x, cursorWorkRect.y, cursorWorkRect.width, cursorWorkRect.height
        };
        const size_t initialThumbCount =
                target.folderDirs.size() + target.folderFiles.size() + target.folderOtherFiles.size();
        WindowRect initialRect;
        if (target.isDirectory) {
            if (target.windowRect.has_value()) {
                const WindowRect req = *target.windowRect;
                const platform::Rect work = platform::monitorWorkAreaAtPoint(
                        req.x + req.width / 2, req.y + req.height / 2);
                const int w = std::clamp(req.width, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.width));
                const int h = std::clamp(req.height, MIN_WINDOW_SIZE, std::max(MIN_WINDOW_SIZE, work.height));
                const int x = std::clamp(req.x, work.x, std::max(work.x, work.x + work.width - w));
                const int y = std::clamp(req.y, work.y, std::max(work.y, work.y + work.height - h));
                initialRect = {x, y, w, h};
            } else {
                initialRect = savedSettings.explorerChromeVisible
                        ? ViewerApp::defaultExplorerWindowRect(launchWorkArea)
                        : centeredThumbWindowRect(initialThumbCount, launchWorkArea, initLayout);
            }
        } else {
            const bool initFs = (initViewMode == ViewSizeMode::Fullscreen);
            if (initFs || savedSettings.blackBackground) {
                initialRect = {launchMonitor.x, launchMonitor.y, launchMonitor.width, launchMonitor.height + WINDOW_ROWS_BELOW_MONITOR};
            } else {
                initialRect = windowRectForImage(target.image.width, target.image.height, launchWorkArea, initViewMode);
            }
        }
        log("Launch monitor (at cursor): " + std::to_string(launchMonitor.width) + "x" + std::to_string(launchMonitor.height)
                + " at (" + std::to_string(launchMonitor.x) + "," + std::to_string(launchMonitor.y) + "), initial rect: "
                + std::to_string(initialRect.width) + "x" + std::to_string(initialRect.height));

        auto firstWin = createWindowApp(shared, initialRect, savedSettings, target.launchedIntoExplorer);
        ViewerApp& app = *firstWin;

        if (target.isDirectory) {
            app.ensureThumbResourcesInitialized();
            app.ensureUiResourcesInitialized();
            app.thumbnailMode = true;
            app.applyBackgroundClearColors();
            app.thumbFolderGen = 1;
            app.thumbDirCount = target.folderDirs.size();
            app.thumbFiles.clear();
            app.thumbFilenamesUtf8.clear();
            app.thumbFiles.reserve(
                    target.folderDirs.size() + target.folderFiles.size() + target.folderOtherFiles.size());
            for (auto& d : target.folderDirs) app.thumbFiles.push_back(std::move(d));
            for (auto& f : target.folderFiles) app.thumbFiles.push_back(std::move(f));
            for (auto& o : target.folderOtherFiles) app.thumbFiles.push_back(std::move(o));
            app.populateThumbAspectRatios(/*probeUncachedImages=*/app.thumbGalleryMode);
            app.thumbSelected = 0;
            app.thumbScrollY = 0.0;
            app.folderIndex.setDirectory(target.path);
            app.folderWatcher.watch(target.path);
            app.syncActiveTabState(target.path);
            app.thumbCache.setFolder(app.thumbFolderGen, app.thumbFiles);
            app.updateWindowTitle(target.path);
            app.prepareExplorerStateAndRegions(initialRect.width, initialRect.height);
            app.preloadVisibleThumbsBeforePresent(initialRect.width, initialRect.height, target.dragGrab ? 120 : 550);
            app.updateSlotLayout(app.active(), initialRect.width, initialRect.height);
            app.setSceneMode(true);
            if (target.dragGrab) {
                int curX = 0, curY = 0;
                if (platform::cursorScreenPos(curX, curY)) {
                    const int nx = curX - target.dragGrabX;
                    const int ny = curY - target.dragGrabY;
                    app.windowHost.setSlotPosition(app.activeSlot, nx, ny);
                    app.tearOffLastWinX = nx;
                    app.tearOffLastWinY = ny;
                }
                if (platform::isPrimaryMouseButtonDown()) {
                    app.tearOffDragActive = true;
                    app.tearOffDragGrabX = target.dragGrabX;
                    app.tearOffDragGrabY = target.dragGrabY;
                }
            }
            app.renderSlot(app.active(), /*waitForPresent=*/true, /*revealIfFirst=*/true);
        } else {
            app.fullscreen = (app.viewSizeMode == ViewSizeMode::Fullscreen);
            if (app.fullscreen || app.blackBackground) {
                app.fullscreenMonitor = launchMonitor;
            }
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
        shared.windows.push_back(std::move(firstWin));
        log("Main event loop started");

        while (!shared.windows.empty()) {
            if (shared.pendingTearOff.has_value()) {
                try {
                    PendingTearOff req = std::exchange(shared.pendingTearOff, std::nullopt).value();
                    spawnTornOffWindow(shared, std::move(req));
                } catch (const std::exception& e) {
                    logError(std::string("spawnTornOffWindow exception: ") + e.what());
                } catch (...) {
                    logError("spawnTornOffWindow unknown exception");
                }
            }
            if (shared.pendingDock.has_value()) {
                try {
                    PendingDock req = std::exchange(shared.pendingDock, std::nullopt).value();
                    dockWindowIntoTarget(shared, std::move(req));
                } catch (const std::exception& e) {
                    logError(std::string("dockWindowIntoTarget exception: ") + e.what());
                } catch (...) {
                    logError("dockWindowIntoTarget unknown exception");
                }
            }
            if (shared.pendingOpenImage.has_value()) {
                try {
                    PendingOpenImage req = std::exchange(shared.pendingOpenImage, std::nullopt).value();
                    spawnImageViewerWindow(shared, std::move(req));
                } catch (const std::exception& e) {
                    logError(std::string("spawnImageViewerWindow exception: ") + e.what());
                } catch (...) {
                    logError("spawnImageViewerWindow unknown exception");
                }
            }
            double waitSeconds = 0.05;
            for (size_t i = 0; i < shared.windows.size(); ) {
                ViewerApp& w = *shared.windows[i];
                if (w.closeRequested ||
                    glfwWindowShouldClose(w.slots[0].window) ||
                    glfwWindowShouldClose(w.slots[1].window)) {
                    ViewerApp* dyingPtr = &w;
                    ViewerApp* focusAfter = w.parentWindow;
                    for (auto& other : shared.windows) {
                        if (other && other->parentWindow == dyingPtr) {
                            other->parentWindow = nullptr;
                        }
                    }
                    if (focusAfter == nullptr || focusAfter == dyingPtr || focusAfter->closeRequested) {
                        focusAfter = nullptr;
                        for (auto& other : shared.windows) {
                            if (other && other.get() != dyingPtr && !other->closeRequested) {
                                focusAfter = other.get();
                                break;
                            }
                        }
                    }
                    // Bring the Explorer window underneath right back to the top BEFORE destroying
                    // this window so Windows never drops focus to another app behind us!
                    if (focusAfter != nullptr) {
                        focusAfter->windowHost.focusSlot(focusAfter->activeSlot);
                        focusAfter->explorerFocused = true;
                        focusAfter->uiDirty = true;
                        focusAfter->needsRender = true;
                    }
                    w.destroy();
                    shared.windows.erase(shared.windows.begin() + static_cast<std::ptrdiff_t>(i));
                    if (focusAfter != nullptr) {
                        focusAfter->windowHost.focusSlot(focusAfter->activeSlot);
                    }
                    continue;
                }
                try {
                    tickWindowApp(w);
                } catch (const std::exception& e) {
                    logError(std::string("tickWindowApp exception: ") + e.what());
                    w.showToast("Unexpected Error", e.what(), ModalTone::Danger, 3200);
                } catch (...) {
                    logError("tickWindowApp unknown exception");
                    w.showToast("Unexpected Error", "An error occurred while updating the view.", ModalTone::Danger, 3200);
                }
                if (w.thumbnailMode && w.thumbCache.hasPendingWork()) {
                    waitSeconds = std::min(waitSeconds, 0.012);
                }
                if (w.thumbnailMode && (w.videoPreviewActive || w.videoPreviewPending)) {
                    waitSeconds = std::min(waitSeconds, w.videoPreviewActive ? 0.008 : 0.025);
                }
                if (!w.thumbnailMode && !w.animPaused &&
                    w.activeAnimation.has_value() && w.activeAnimation->isAnimated()) {
                    const auto now = std::chrono::steady_clock::now();
                    const auto remMs = std::chrono::duration_cast<std::chrono::milliseconds>(w.nextAnimFrameTime - now).count();
                    waitSeconds = std::min(waitSeconds, std::max(0.004, static_cast<double>(remMs) * 0.001));
                }
                if (w.hasActiveToast()) {
                    waitSeconds = std::min(waitSeconds, w.isToastAnimating() ? 0.008 : 0.030);
                }
                if (w.thumbnailMode && w.searchFocused && !w.modalActive) {
                    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - w.searchCaretEpoch).count();
                    const bool vis = ((ms / 530) % 2) == 0;
                    if (vis != w.lastSearchCaretVisible) {
                        w.uiDirty = true;
                        w.needsRender = true;
                    }
                    waitSeconds = std::min(waitSeconds, 0.08);
                }
                if (w.tearOffDragActive) {
                    waitSeconds = std::min(waitSeconds, 0.004);
                }
                i++;
            }
            if (shared.windows.empty()) break;
            if (shared.pendingTearOff.has_value() || shared.pendingDock.has_value() || shared.pendingOpenImage.has_value()) continue;

            // Quietly pre-warm one hidden spare Explorer window whenever any window has 2+ tabs
            // and the UI is idle, so tearing off a tab opens in ~5ms with zero creation stall.
            if (shared.spareWindow == nullptr) {
                ViewerApp* multiTabWin = nullptr;
                bool anyBusy = false;
                for (auto& wp : shared.windows) {
                    if (!wp) continue;
                    if (wp->tabDragging || wp->tearOffDragActive || wp->navSplitterDragging ||
                        wp->navScrollbarDragging || wp->gridScrollbarDragging ||
                        wp->needsRender || wp->pendingAsyncTabReload || wp->modalActive) {
                        anyBusy = true;
                        break;
                    }
                    if (wp->thumbnailMode && wp->explorerTabs.size() >= 2 && multiTabWin == nullptr) {
                        multiTabWin = wp.get();
                    }
                }
                if (!anyBusy && multiTabWin != nullptr) {
                    const WindowRect matchRect = multiTabWin->currentWindowRect();
                    if (matchRect.width >= MIN_WINDOW_SIZE && matchRect.height >= MIN_WINDOW_SIZE) {
                        AppSettings spareSettings;
                        spareSettings.thumbCellSize = multiTabWin->thumbLayout.cellSize;
                        spareSettings.navPaneWidthDip = multiTabWin->navPaneWidthDip;
                        spareSettings.explorerChromeVisible = multiTabWin->explorerChromeVisible;
                        spareSettings.thumbCaptionsVisible = multiTabWin->thumbCaptionsVisible;
                        spareSettings.thumbGalleryMode = multiTabWin->thumbGalleryMode;
                        spareSettings.sortOrder = (multiTabWin->folderIndex.sortOrder() == FolderSortOrder::Name) ? 1 : 0;
                        auto sp = createWindowApp(shared, matchRect, spareSettings, /*launchedIntoExplorer=*/true);
                        sp->ensureThumbResourcesInitialized();
                        sp->ensureUiResourcesInitialized();
                        shared.spareWindow = std::move(sp);
                    }
                }
            }

            glfwWaitEventsTimeout(waitSeconds);
        }
        log("Main event loop exited (all windows closed)");
    } catch (...) {
        target.image.release();
        if (shared.spareWindow) {
            shared.spareWindow->destroy();
            shared.spareWindow.reset();
        }
        for (auto& w : shared.windows) {
            if (w) w->destroy();
        }
        shared.windows.clear();
        shared.destroy();
        glfwTerminate();
        throw;
    }

    if (shared.spareWindow) {
        shared.spareWindow->destroy();
        shared.spareWindow.reset();
    }
    for (auto& w : shared.windows) {
        if (w) w->destroy();
    }
    shared.windows.clear();
    shared.destroy();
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
        flushCapturedStderrToLog();
        showUserMessage("Path does not exist: " + utf8FromPath(cleanTarget), true);
        return 1;
    }

    StartupTarget target;
    target.path = cleanTarget;
    target.windowRect = options.windowRect;
    target.dragGrab = options.dragGrab;
    target.dragGrabX = options.dragGrabX;
    target.dragGrabY = options.dragGrabY;
    if (std::filesystem::is_directory(cleanTarget, fsEc) && !fsEc) {
        target.isDirectory = true;
        target.launchedIntoExplorer = true;
        const AppSettings initSettings = SettingsStore::loadForFolder(cleanTarget);
        FolderIndex probe;
        probe.setSortOrder(initSettings.sortOrder == 1 ? FolderSortOrder::Name : FolderSortOrder::LastModified);
        probe.setDirectory(cleanTarget);
        target.folderDirs = probe.allDirectories();
        target.folderFiles = probe.allFiles();
        target.folderOtherFiles = probe.allOtherFiles();
        log("Startup directory indexed: dirs=" + std::to_string(target.folderDirs.size())
                + ", images=" + std::to_string(target.folderFiles.size())
                + ", other=" + std::to_string(target.folderOtherFiles.size()));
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
