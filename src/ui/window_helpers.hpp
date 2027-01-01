#pragma once

#include "platform/platform.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

struct GLFWmonitor;
struct GLFWwindow;

// Window sizing & backdrop constants shared across borderless application windows.
constexpr int DEFAULT_WINDOW_WIDTH = 800;
constexpr int DEFAULT_WINDOW_HEIGHT = 600;
constexpr int MIN_WINDOW_SIZE = 64;
constexpr double MAX_FIT_SCREEN_FRACTION = 0.80;
// One extra row below the monitor prevents OS compositors from promoting a monitor-sized
// borderless window into exclusive fullscreen.
constexpr int WINDOW_ROWS_BELOW_MONITOR = 1;

// Dark neutral backdrop shown behind transparent images, letterbox margins, and content areas.
constexpr float CLEAR_SRGB = 0.08f;
constexpr float CLEAR_LINEAR = 0.007f;

using WindowId = uint64_t;
constexpr WindowId INVALID_WINDOW_ID = 0;

using WindowRect = platform::Rect;
using PixelRect = platform::PixelRect;

struct MonitorBounds {
    int x = 0;
    int y = 0;
    int width = 1920;
    int height = 1080;
};

inline platform::Rect toPlatformRect(const MonitorBounds& m) {
    return {m.x, m.y, m.width, m.height};
}

MonitorBounds boundsOfMonitor(GLFWmonitor* monitor);
MonitorBounds monitorForWindow(GLFWwindow* window);

// Sizes a window to contentWidth x contentHeight (clamped to 80% if larger), centered on monitor.
inline WindowRect centeredWindowRect(const int contentWidth, const int contentHeight, const MonitorBounds& monitor) {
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
