#include "explorer/explorer_window.hpp"

#include <GLFW/glfw3.h>

#include <algorithm>
#include <cmath>
#include <exception>
#include <string>

// =============================================================================
// GLFW window input callbacks routed through UiInputRouter & active ViewMode
// =============================================================================

namespace {

void onChar(GLFWwindow* window, const unsigned int codepoint) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;
    if (app->thumbnailMode) {
        app->inputRouter.dispatchChar(app, codepoint);
    } else {
        app->overlays.dispatchChar(*app, codepoint);
    }
}

void onKey(GLFWwindow* window, const int key, const int scancode, const int action, const int mods) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr) return;
    if (app->overlays.dispatchKey(*app, key, scancode, action, mods)) return;
    if (app->modals.isTransferInProgress()) return;
    if (app->thumbnailMode && app->inputRouter.dispatchKey(app, key, scancode, action, mods)) return;
    app->activeViewMode().onKey(*app, key, scancode, action, mods);
}

void onMouseButton(GLFWwindow* window, const int button, const int action, const int mods) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || window != app->activeWindow()) return;

    double cx = 0.0, cy = 0.0;
    glfwGetCursorPos(window, &cx, &cy);
    if (app->modals.isTransferInProgress()) {
        app->overlays.dispatchMouseButton(*app, button, action, mods, cx, cy);
        return;
    }

    if (app->thumbnailMode) {
        const float px = static_cast<float>(cx);
        const float py = static_cast<float>(cy);
        if (action == GLFW_PRESS) {
            app->inputRouter.dispatchMouseDown(app, px, py, button, mods);
        } else if (action == GLFW_RELEASE) {
            app->inputRouter.dispatchMouseUp(app, px, py, button, mods);
        }
        return;
    }

    if (app->overlays.dispatchMouseButton(*app, button, action, mods, cx, cy)) return;

    if (button == GLFW_MOUSE_BUTTON_MIDDLE && action == GLFW_PRESS) {
        app->commands.enqueue(WindowCommandKind::ResetZoom);
        return;
    }
    if (button == GLFW_MOUSE_BUTTON_LEFT) {
        if (action == GLFW_PRESS && app->isImageZoomed()) {
            int sx = 0, sy = 0;
            if (platform::cursorScreenPos(sx, sy)) {
                app->panLastCursorX = static_cast<double>(sx);
                app->panLastCursorY = static_cast<double>(sy);
            } else {
                app->panLastCursorX = cx;
                app->panLastCursorY = cy;
            }
            app->panningImage = true;
        } else if (action == GLFW_RELEASE) {
            app->panningImage = false;
        }
    }
}

void onCursorPos(GLFWwindow* window, const double xpos, const double ypos) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || window != app->activeWindow()) return;

    if (app->thumbnailMode) {
        app->inputRouter.dispatchMouseMove(app, static_cast<float>(xpos), static_cast<float>(ypos));
        return;
    }

    if (app->overlays.dispatchCursorPos(*app, xpos, ypos)) return;

    if (!app->panningImage) return;
    if (glfwGetMouseButton(window, GLFW_MOUSE_BUTTON_LEFT) != GLFW_PRESS || !app->isImageZoomed()) {
        app->panningImage = false;
        return;
    }
    int curSX = 0, curSY = 0;
    const bool hasScreen = platform::cursorScreenPos(curSX, curSY);
    const double curX = hasScreen ? static_cast<double>(curSX) : xpos;
    const double curY = hasScreen ? static_cast<double>(curSY) : ypos;
    const double dx = curX - app->panLastCursorX;
    const double dy = curY - app->panLastCursorY;
    app->panLastCursorX = curX;
    app->panLastCursorY = curY;
    if (dx != 0.0 || dy != 0.0) {
        const int fbW = app->active().viewportWidth;
        const int fbH = app->active().viewportHeight;
        int vpLeft = 0, vpTop = 0, vpW = fbW, vpH = fbH;
        app->imageView.activeViewportSize(fbW, fbH, vpLeft, vpTop, vpW, vpH);
        const int effW = app->effectiveImageWidth();
        const int effH = app->effectiveImageHeight();
        double maxPanX = 0.0;
        double maxPanY = 0.0;
        if (effW > 0 && effH > 0 && vpW > 0 && vpH > 0) {
            const double fitScale = std::min(
                    static_cast<double>(vpW) / static_cast<double>(effW),
                    static_cast<double>(vpH) / static_cast<double>(effH));
            maxPanX = std::max(0.0, (static_cast<double>(effW) * fitScale * app->zoomLevel - static_cast<double>(vpW)) * 0.5);
            maxPanY = std::max(0.0, (static_cast<double>(effH) * fitScale * app->zoomLevel - static_cast<double>(vpH)) * 0.5);
        }

        const double desiredPanX = app->panPxX + dx;
        const double clampedPanX = std::clamp(desiredPanX, -maxPanX, maxPanX);
        const double overflowX = desiredPanX - clampedPanX;

        const double desiredPanY = app->panPxY + dy;
        const double clampedPanY = std::clamp(desiredPanY, -maxPanY, maxPanY);
        const double overflowY = desiredPanY - clampedPanY;

        const bool panned = (clampedPanX != app->panPxX) || (clampedPanY != app->panPxY);
        app->panPxX = clampedPanX;
        app->panPxY = clampedPanY;

        if (!app->useMonitorBackdropWindow()) {
            const int moveWinDx = static_cast<int>(std::lround(overflowX));
            const int moveWinDy = static_cast<int>(std::lround(overflowY));
            if (moveWinDx != 0 || moveWinDy != 0) {
                const WindowRect cur = app->currentWindowRect();
                app->windowHost.setSlotPosition(app->surface.activeSlot, cur.x + moveWinDx, cur.y + moveWinDy);
            }
        }
        if (panned) {
            app->renderer.updateSlotLayout(app->active(), fbW, fbH);
            app->needsRender = true;
        }
    }
}

void onScroll(GLFWwindow* window, const double xoffset, const double yoffset) {
    auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window));
    if (app == nullptr || app->modals.isTransferInProgress() ||
        window != app->activeWindow() || yoffset == 0.0) {
        return;
    }
    if (app->overlays.dispatchScroll(*app, xoffset, yoffset)) return;
    app->activeViewMode().onScroll(*app, xoffset, yoffset);
}

void onFramebufferSize(GLFWwindow* window, const int width, const int height) {
    if (width <= 0 || height <= 0) return;
    if (auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window))) {
        if (app->suppressResizeRender || window != app->activeWindow()) return;
        app->resizePendingPresent = true;
        app->needsRender = true;
        if (!app->shown) return;
        // Render synchronously on WM_SIZE (Windows coalesces mouse moves during SC_SIZE)
        // so the newly-sized SwapChain is already presented before DWM composites the frame.
        app->renderer.renderSlot(app->active());
    }
}

void onWindowRefresh(GLFWwindow* window) {
    if (auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window))) {
        if (app->suppressResizeRender || window != app->activeWindow() || !app->shown) return;
        int curW = 0, curH = 0;
        app->windowHost.getClientSize(app->surface.activeSlot, curW, curH);
        // Avoid submitting a duplicate frame immediately after WM_SIZE already presented this size.
        if (!app->needsRender &&
            curW == app->lastPresentedWidth &&
            curH == app->lastPresentedHeight) {
            return;
        }
        app->renderer.renderSlot(app->active());
    }
}

void onDrop(GLFWwindow* window, const int pathCount, const char** paths) {
    if (pathCount <= 0 || paths == nullptr || paths[0] == nullptr) return;
    if (auto* app = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(window))) {
        if (app->modals.isTransferInProgress()) return;
        app->commands.enqueue(WindowCommand::dropPath(pathFromUtf8(paths[0])));
    }
}

}  // namespace

void attachViewerGlfwCallbacks(GLFWwindow* window) {
    glfwSetKeyCallback(window, [](GLFWwindow* w, int k, int s, int a, int m) {
        try { onKey(w, k, s, a, m); }
        catch (const std::exception& e) { logError(std::string("onKey exception: ") + e.what()); }
        catch (...) { logError("onKey unknown exception"); }
    });
    glfwSetCharCallback(window, [](GLFWwindow* w, unsigned int cp) {
        try { onChar(w, cp); }
        catch (const std::exception& e) { logError(std::string("onChar exception: ") + e.what()); }
        catch (...) { logError("onChar unknown exception"); }
    });
    glfwSetMouseButtonCallback(window, [](GLFWwindow* w, int b, int a, int m) {
        try { onMouseButton(w, b, a, m); }
        catch (const std::exception& e) { logError(std::string("onMouseButton exception: ") + e.what()); }
        catch (...) { logError("onMouseButton unknown exception"); }
    });
    glfwSetCursorPosCallback(window, [](GLFWwindow* w, double x, double y) {
        try { onCursorPos(w, x, y); }
        catch (const std::exception& e) { logError(std::string("onCursorPos exception: ") + e.what()); }
        catch (...) { logError("onCursorPos unknown exception"); }
    });
    glfwSetCursorEnterCallback(window, [](GLFWwindow* w, int entered) {
        try {
            if (entered == GLFW_FALSE) {
                if (auto* a = static_cast<ExplorerWindow*>(glfwGetWindowUserPointer(w)); a != nullptr) {
                    if (a->thumbnailMode) {
                        a->inputRouter.dispatchMouseLeave(a);
                    }
                    a->thumbGrid.stopVideoPreview();
                }
            }
        } catch (const std::exception& e) {
            logError(std::string("onCursorEnter exception: ") + e.what());
        } catch (...) {
            logError("onCursorEnter unknown exception");
        }
    });
    glfwSetScrollCallback(window, [](GLFWwindow* w, double x, double y) {
        try { onScroll(w, x, y); }
        catch (const std::exception& e) { logError(std::string("onScroll exception: ") + e.what()); }
        catch (...) { logError("onScroll unknown exception"); }
    });
    glfwSetFramebufferSizeCallback(window, [](GLFWwindow* w, int fw, int fh) {
        try { onFramebufferSize(w, fw, fh); }
        catch (const std::exception& e) { logError(std::string("onFramebufferSize exception: ") + e.what()); }
        catch (...) { logError("onFramebufferSize unknown exception"); }
    });
    glfwSetWindowRefreshCallback(window, [](GLFWwindow* w) {
        try { onWindowRefresh(w); }
        catch (const std::exception& e) { logError(std::string("onWindowRefresh exception: ") + e.what()); }
        catch (...) { logError("onWindowRefresh unknown exception"); }
    });
    glfwSetDropCallback(window, [](GLFWwindow* w, int count, const char** paths) {
        try { onDrop(w, count, paths); }
        catch (const std::exception& e) { logError(std::string("onDrop exception: ") + e.what()); }
        catch (...) { logError("onDrop unknown exception"); }
    });
}
