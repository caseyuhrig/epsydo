#pragma once

#include "platform/platform.hpp"
#include "ui/ui_primitives.hpp"

#include <filament/VertexBuffer.h>
#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

namespace filament {
class Renderer;
class SwapChain;
class View;
}  // namespace filament

// Window sizing & backdrop constants shared across borderless Vulkan windows.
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

struct MonitorBounds {
    int x = 0;
    int y = 0;
    int width = 1920;
    int height = 1080;
};

inline platform::Rect toPlatformRect(const MonitorBounds& m) {
    return {m.x, m.y, m.width, m.height};
}

inline void configureUiVertex(filament::VertexBuffer::Builder& b) {
    b.attribute(filament::VertexAttribute::POSITION, 0, filament::VertexBuffer::AttributeType::FLOAT3,
            offsetof(UiVertex, x), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::COLOR, 0, filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(UiVertex, r), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::UV0, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(UiVertex, u), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::UV1, 0, filament::VertexBuffer::AttributeType::FLOAT2,
            offsetof(UiVertex, mode), sizeof(UiVertex))
     .attribute(filament::VertexAttribute::CUSTOM0, 0, filament::VertexBuffer::AttributeType::FLOAT4,
            offsetof(UiVertex, halfW), sizeof(UiVertex));
}

inline MonitorBounds boundsOfMonitor(GLFWmonitor* monitor) {
    MonitorBounds bounds;
    if (monitor == nullptr) return bounds;
    glfwGetMonitorPos(monitor, &bounds.x, &bounds.y);
    if (const GLFWvidmode* mode = glfwGetVideoMode(monitor)) {
        bounds.width = mode->width;
        bounds.height = mode->height;
    }
    return bounds;
}

inline MonitorBounds monitorForWindow(GLFWwindow* window) {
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

inline void showUserMessage(const std::string& message, const bool isError) {
    const bool wroteConsole = platform::writeConsole(message);
    if (!wroteConsole) {
        platform::showMessageDialog(nullptr, "epsydo", message, isError);
    }
}
