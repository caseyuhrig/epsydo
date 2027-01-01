#include "platform/platform.hpp"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include "platform/win32_internal.hpp"
#include "platform/win32_raii.hpp"
#include "core/logging.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWCP_DONOTROUND
#define DWMWCP_DONOTROUND 1
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef WM_DWMCOLORIZATIONCOLORCHANGED
#define WM_DWMCOLORIZATIONCOLORCHANGED 0x0320
#endif

namespace platform {

namespace {

constexpr int MIN_WINDOW_SIZE = 64;
constexpr int RESIZE_BORDER_PX = 8;
constexpr auto CURSOR_HIDE_DELAY = std::chrono::seconds(3);

constexpr wchar_t OWNER_WINDOW_CLASS[] = L"epsydo_owner_window";

}  // namespace

struct WindowHost::Impl {
    struct SlotData {
        GLFWwindow* window = nullptr;
        HWND hwnd = nullptr;
        WNDPROC originalWndProc = nullptr;
        PixelRect clipRect;
    };

    WindowHostCallbacks cb;
    SlotData slots[2];
    int currentActiveSlot = 0;
    bool shown = false;
    bool windowFocused = true;

    HWND ownerHwnd = nullptr;
    std::wstring ownerClassName;
    win32_internal::AppIcons appIcons;
    win32_internal::AppIcons customWindowIcons;
    std::filesystem::path lastIconPath;
    bool lastIconIsDir = false;
    bool hasAppliedWindowIcon = false;

    // Cursor auto-hide & shape state.
    POINT lastCursorPos{};
    std::chrono::steady_clock::time_point lastCursorMoveTime{};
    bool cursorHidden = false;
    CursorShape cursorShape = CursorShape::Arrow;

    static HCURSOR cursorHandleForShape(const CursorShape shape) {
        switch (shape) {
            case CursorShape::Hand:
                return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_HAND));
            case CursorShape::ResizeEW:
                return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZEWE));
            case CursorShape::IBeam:
                return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_IBEAM));
            case CursorShape::Arrow:
            default:
                return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        }
    }

    SlotData* findSlot(HWND hwnd) {
        if (hwnd == nullptr) return nullptr;
        for (SlotData& s : slots) {
            if (s.hwnd == hwnd) return &s;
        }
        return nullptr;
    }

    HWND activeHwnd() const {
        return slots[currentActiveSlot].hwnd;
    }

    void syncOwnerPositionToHwnd(HWND hwnd, const bool onlyIfMonitorChanged) const {
        if (ownerHwnd == nullptr || !IsWindow(ownerHwnd) || IsIconic(ownerHwnd)) return;
        if (hwnd == nullptr || !IsWindow(hwnd) || IsIconic(hwnd)) return;

        RECT r{};
        if (!GetWindowRect(hwnd, &r)) return;
        if (r.right <= r.left || r.bottom <= r.top) return;

        HMONITOR targetMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        if (targetMon == nullptr) return;
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(targetMon, &mi)) return;

        int targetX = (r.left + r.right) / 2;
        int targetY = (r.top + r.bottom) / 2;
        targetX = std::clamp(targetX, static_cast<int>(mi.rcMonitor.left),
                             static_cast<int>(mi.rcMonitor.right - 1));
        targetY = std::clamp(targetY, static_cast<int>(mi.rcMonitor.top),
                             static_cast<int>(mi.rcMonitor.bottom - 1));

        RECT ownerRect{};
        if (GetWindowRect(ownerHwnd, &ownerRect)) {
            if (onlyIfMonitorChanged) {
                HMONITOR ownerMon = MonitorFromWindow(ownerHwnd, MONITOR_DEFAULTTONEAREST);
                const POINT ownerPt{ownerRect.left, ownerRect.top};
                if (ownerMon == targetMon && PtInRect(&mi.rcMonitor, ownerPt)) {
                    return;
                }
            } else if (ownerRect.left == targetX && ownerRect.top == targetY) {
                return;
            }
        }

        SetWindowPos(ownerHwnd, nullptr, targetX, targetY, 0, 0,
                SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    void focusSlotIfShown(const int focusSlotIndex) const {
        if (shown && focusSlotIndex >= 0 && focusSlotIndex < 2) {
            HWND target = slots[focusSlotIndex].hwnd;
            if (target != nullptr && IsWindow(target)) {
                SetForegroundWindow(target);
                SetFocus(target);
            }
        }
    }

    bool isPointOverImageBody(HWND hwnd, const POINT screenPt) const {
        if (hwnd == nullptr || WindowFromPoint(screenPt) != hwnd) return false;
        if (cb.isMonitorBackdropActive && cb.isMonitorBackdropActive()) return true;
        RECT rc{};
        if (!GetWindowRect(hwnd, &rc)) return false;
        return screenPt.x >= rc.left + RESIZE_BORDER_PX &&
               screenPt.x < rc.right - RESIZE_BORDER_PX &&
               screenPt.y >= rc.top + RESIZE_BORDER_PX &&
               screenPt.y < rc.bottom - RESIZE_BORDER_PX;
    }

    void resetCursorIdle(const int activeSlot, const bool unhide) {
        GetCursorPos(&lastCursorPos);
        lastCursorMoveTime = std::chrono::steady_clock::now();
        if (unhide && cursorHidden) {
            cursorHidden = false;
            SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW)));
            HWND h = (activeSlot >= 0 && activeSlot < 2) ? slots[activeSlot].hwnd : activeHwnd();
            if (h != nullptr) {
                PostMessageW(h, WM_SETCURSOR, reinterpret_cast<WPARAM>(h), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
            }
        }
    }

    inline static std::unordered_map<HWND, Impl*> gHwndToHost;
    inline static std::atomic<uint64_t> gNextOwnerClassId{1};

    static Impl* findHost(HWND hwnd) {
        if (hwnd == nullptr) return nullptr;
        const auto it = gHwndToHost.find(hwnd);
        return (it != gHwndToHost.end()) ? it->second : nullptr;
    }

    static LRESULT CALLBACK ownerWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            if (cs != nullptr && cs->lpCreateParams != nullptr) {
                gHwndToHost[hwnd] = static_cast<Impl*>(cs->lpCreateParams);
            }
        }
        Impl* host = findHost(hwnd);
        if (msg == WM_GETICON && host != nullptr) {
            HICON big = host->customWindowIcons.big ? host->customWindowIcons.big.get() : host->appIcons.big.get();
            HICON smallIc = host->customWindowIcons.smallIcon ? host->customWindowIcons.smallIcon.get() : host->appIcons.smallIcon.get();
            if (wParam == ICON_BIG && big != nullptr) {
                return reinterpret_cast<LRESULT>(big);
            }
            if ((wParam == ICON_SMALL || wParam == ICON_SMALL2) && smallIc != nullptr) {
                return reinterpret_cast<LRESULT>(smallIc);
            }
        }
        if (msg == WM_CLOSE) {
            if (host != nullptr) {
                if (host->cb.blocksCloseAndContextMenu && host->cb.blocksCloseAndContextMenu()) {
                    if (HWND target = host->activeHwnd(); target != nullptr) {
                        SetForegroundWindow(target);
                        FlashWindow(target, TRUE);
                    }
                    return 0;
                }
                if (host->cb.onCloseRequested) {
                    host->cb.onCloseRequested();
                }
            }
            return 0;
        }
        if (msg == WM_ACTIVATE && LOWORD(wParam) != WA_INACTIVE && HIWORD(wParam) == 0) {
            if (host != nullptr && host->shown && host->activeHwnd() != nullptr) {
                HWND target = host->activeHwnd();
                SetWindowPos(target, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                SetForegroundWindow(target);
                SetFocus(target);
            }
            return 0;
        }
        if (msg == WM_SETFOCUS) {
            if (host != nullptr && host->shown && !IsIconic(hwnd) && host->activeHwnd() != nullptr) {
                SetFocus(host->activeHwnd());
            }
            return 0;
        }
        if (msg == WM_SIZE && wParam == SIZE_RESTORED) {
            if (host != nullptr && host->shown && host->activeHwnd() != nullptr) {
                HWND target = host->activeHwnd();
                host->syncOwnerPositionToHwnd(target, /*onlyIfMonitorChanged=*/true);
                SetWindowPos(target, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
                SetForegroundWindow(target);
                SetFocus(target);
                if (host->cb.onNeedRender) host->cb.onNeedRender();
            }
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    static LRESULT CALLBACK borderlessWindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        try {
            Impl* host = findHost(hwnd);
            const bool blocked = host != nullptr && host->cb.blocksCloseAndContextMenu &&
                    host->cb.blocksCloseAndContextMenu();
            const bool customChrome = host != nullptr && host->cb.hasCustomChrome &&
                    host->cb.hasCustomChrome();

            if (msg == WM_DISPLAYCHANGE && host != nullptr) {
                host->syncOwnerPositionToHwnd(host->activeHwnd(), /*onlyIfMonitorChanged=*/false);
                if (host->cb.onDisplayChanged) {
                    host->cb.onDisplayChanged();
                }
            }
            if ((msg == WM_SETTINGCHANGE || msg == WM_DWMCOLORIZATIONCOLORCHANGED || msg == WM_THEMECHANGED) &&
                host != nullptr && host->cb.onThemeChanged) {
                host->cb.onThemeChanged();
            }
            if (msg == WM_ACTIVATE && host != nullptr) {
                const bool nowFocused = (LOWORD(wParam) != WA_INACTIVE);
                const HWND otherHwnd = reinterpret_cast<HWND>(lParam);
                const bool activatingSiblingSlot =
                        !nowFocused && otherHwnd != nullptr && host->findSlot(otherHwnd) != nullptr;
                if (!activatingSiblingSlot && nowFocused != host->windowFocused) {
                    host->windowFocused = nowFocused;
                    if (host->cb.onFocusChanged) {
                        host->cb.onFocusChanged(nowFocused);
                    }
                }
            }
            if (msg == WM_CLOSE && blocked) {
                FlashWindow(hwnd, TRUE);
                return 0;
            }
            if (msg == WM_NCHITTEST) {
                if (host != nullptr && host->cb.isMonitorBackdropActive &&
                    host->cb.isMonitorBackdropActive()) {
                    return HTCLIENT;
                }
                const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
                const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));

                if (host != nullptr && host->cb.hitTestOverlayClient) {
                    POINT clientPt{x, y};
                    if (ScreenToClient(hwnd, &clientPt) &&
                        host->cb.hitTestOverlayClient(clientPt.x, clientPt.y)) {
                        return HTCLIENT;
                    }
                }

                if (customChrome && host->cb.hitTestCustomChrome) {
                    POINT clientPt{x, y};
                    if (ScreenToClient(hwnd, &clientPt)) {
                        const ChromeHit hit = host->cb.hitTestCustomChrome(clientPt.x, clientPt.y);
                        switch (hit) {
                            case ChromeHit::Caption: return HTCAPTION;
                            case ChromeHit::ResizeLeft: return HTLEFT;
                            case ChromeHit::ResizeRight: return HTRIGHT;
                            case ChromeHit::ResizeTop: return HTTOP;
                            case ChromeHit::ResizeBottom: return HTBOTTOM;
                            case ChromeHit::ResizeTopLeft: return HTTOPLEFT;
                            case ChromeHit::ResizeTopRight: return HTTOPRIGHT;
                            case ChromeHit::ResizeBottomLeft: return HTBOTTOMLEFT;
                            case ChromeHit::ResizeBottomRight: return HTBOTTOMRIGHT;
                            default: return HTCLIENT;
                        }
                    }
                    return HTCLIENT;
                }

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

                if (host != nullptr && host->cb.blocksClientBackgroundDrag && host->cb.blocksClientBackgroundDrag()) {
                    return HTCLIENT;
                }
                return HTCAPTION;
            }
            if (msg == WM_NCLBUTTONDOWN) {
                if (host != nullptr && host->cb.onNonClientMouseDown) {
                    host->cb.onNonClientMouseDown();
                }
                WPARAM wmsz = 0;
                switch (wParam) {
                    case HTLEFT:        wmsz = WMSZ_LEFT; break;
                    case HTRIGHT:       wmsz = WMSZ_RIGHT; break;
                    case HTTOP:         wmsz = WMSZ_TOP; break;
                    case HTBOTTOM:      wmsz = WMSZ_BOTTOM; break;
                    case HTTOPLEFT:     wmsz = WMSZ_TOPLEFT; break;
                    case HTTOPRIGHT:    wmsz = WMSZ_TOPRIGHT; break;
                    case HTBOTTOMLEFT:  wmsz = WMSZ_BOTTOMLEFT; break;
                    case HTBOTTOMRIGHT: wmsz = WMSZ_BOTTOMRIGHT; break;
                    default: break;
                }
                if (wmsz != 0) {
                    if (host != nullptr) {
                        host->resetCursorIdle(host->currentActiveSlot, true);
                    }
                    SendMessageW(hwnd, WM_SYSCOMMAND, SC_SIZE | wmsz, lParam);
                    return 0;
                }
            }
            if ((msg == WM_MOUSEMOVE || msg == WM_NCMOUSEMOVE) && host != nullptr) {
                POINT pt{};
                GetCursorPos(&pt);
                if (pt.x != host->lastCursorPos.x || pt.y != host->lastCursorPos.y) {
                    host->lastCursorPos = pt;
                    host->lastCursorMoveTime = std::chrono::steady_clock::now();
                    host->cursorHidden = false;
                }
            }
            if ((msg == WM_LBUTTONDOWN || msg == WM_NCLBUTTONDOWN ||
                 msg == WM_RBUTTONDOWN || msg == WM_NCRBUTTONDOWN) && host != nullptr) {
                host->resetCursorIdle(host->currentActiveSlot, true);
            }
            if (msg == WM_SETCURSOR && host != nullptr) {
                const WORD hit = LOWORD(lParam);
                switch (hit) {
                    case HTLEFT:
                    case HTRIGHT:
                        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZEWE)));
                        return TRUE;
                    case HTTOP:
                    case HTBOTTOM:
                        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZENS)));
                        return TRUE;
                    case HTTOPLEFT:
                    case HTBOTTOMRIGHT:
                        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZENWSE)));
                        return TRUE;
                    case HTTOPRIGHT:
                    case HTBOTTOMLEFT:
                        SetCursor(LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZENESW)));
                        return TRUE;
                    default:
                        break;
                }
                if (host->cursorHidden && !customChrome) {
                    if (hit == HTCLIENT || hit == HTCAPTION) {
                        SetCursor(nullptr);
                        return TRUE;
                    }
                } else if (hit == HTCLIENT && customChrome) {
                    SetCursor(Impl::cursorHandleForShape(host->cursorShape));
                    return TRUE;
                }
            }
            if ((msg == WM_XBUTTONDOWN || msg == WM_NCXBUTTONDOWN) && host != nullptr && !blocked) {
                const WORD btn = GET_XBUTTON_WPARAM(wParam);
                if (btn == XBUTTON1 || btn == XBUTTON2) {
                    return TRUE;
                }
            }
            if ((msg == WM_XBUTTONUP || msg == WM_NCXBUTTONUP) && host != nullptr && !blocked) {
                const WORD btn = GET_XBUTTON_WPARAM(wParam);
                if (btn == XBUTTON1) {
                    if (host->cb.onNavigateBackRequested) host->cb.onNavigateBackRequested();
                    return TRUE;
                }
                if (btn == XBUTTON2) {
                    if (host->cb.onNavigateForwardRequested) host->cb.onNavigateForwardRequested();
                    return TRUE;
                }
            }
            if (msg == WM_APPCOMMAND && host != nullptr && !blocked) {
                const WORD cmd = GET_APPCOMMAND_LPARAM(lParam);
                if (cmd == APPCOMMAND_BROWSER_BACKWARD) {
                    if (host->cb.onNavigateBackRequested) host->cb.onNavigateBackRequested();
                    return TRUE;
                }
                if (cmd == APPCOMMAND_BROWSER_FORWARD) {
                    if (host->cb.onNavigateForwardRequested) host->cb.onNavigateForwardRequested();
                    return TRUE;
                }
            }
            if (msg == WM_KEYDOWN && host != nullptr && !blocked) {
                if (wParam == VK_BROWSER_BACK) {
                    if (host->cb.onNavigateBackRequested) host->cb.onNavigateBackRequested();
                    return 0;
                }
                if (wParam == VK_BROWSER_FORWARD) {
                    if (host->cb.onNavigateForwardRequested) host->cb.onNavigateForwardRequested();
                    return 0;
                }
            }
            if (msg == WM_NCRBUTTONDOWN) {
                return 0;
            }
            if (msg == WM_NCRBUTTONUP) {
                if (!blocked && host != nullptr && host->cb.onContextMenuRequested) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    host->cb.onContextMenuRequested(pt.x, pt.y);
                }
                return 0;
            }
            if (msg == WM_RBUTTONUP) {
                if (!blocked && host != nullptr && host->cb.onContextMenuRequested) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    host->cb.onContextMenuRequested(pt.x, pt.y);
                }
                // Always fall through to GLFW's original WndProc so it clears GLFW_MOUSE_BUTTON_RIGHT
                // and releases the Win32 mouse capture acquired on WM_RBUTTONDOWN; otherwise SetCapture
                // stays stuck on the HWND and blocks subsequent HTCAPTION window drags / edge resizes.
            }
            if (msg == WM_ENTERSIZEMOVE && host != nullptr) {
                SetTimer(hwnd, 0x51A3, 12, nullptr);
            }
            if (msg == WM_TIMER && wParam == 0x51A3 && host != nullptr) {
                if (host->cb.onLiveResizeTick) {
                    host->cb.onLiveResizeTick(false);
                }
                return 0;
            }
            if (msg == WM_EXITSIZEMOVE && host != nullptr) {
                KillTimer(hwnd, 0x51A3);
                if (hwnd == host->activeHwnd()) {
                    host->syncOwnerPositionToHwnd(hwnd, /*onlyIfMonitorChanged=*/false);
                }
                if (host->cb.onLiveResizeTick) {
                    host->cb.onLiveResizeTick(true);
                }
            }
            if (msg == WM_WINDOWPOSCHANGED && host != nullptr && hwnd == host->activeHwnd()) {
                const auto* pos = reinterpret_cast<const WINDOWPOS*>(lParam);
                if (pos != nullptr &&
                    ((pos->flags & (SWP_NOMOVE | SWP_NOSIZE)) != (SWP_NOMOVE | SWP_NOSIZE) ||
                     (pos->flags & SWP_SHOWWINDOW) != 0)) {
                    host->syncOwnerPositionToHwnd(hwnd, /*onlyIfMonitorChanged=*/true);
                }
            }
            if (msg == WM_WINDOWPOSCHANGING) {
                auto* pos = reinterpret_cast<WINDOWPOS*>(lParam);
                // Only suppress bitblt copying when the window is actually resizing;
                // setting SWP_NOCOPYBITS on pure moves or show causes DWM to discard live Vulkan pixels!
                if ((pos->flags & SWP_NOSIZE) == 0) {
                    pos->flags |= SWP_NOCOPYBITS;
                }
            }
            if (msg == WM_GETMINMAXINFO) {
                auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
                info->ptMinTrackSize.x = MIN_WINDOW_SIZE;
                info->ptMinTrackSize.y = MIN_WINDOW_SIZE;
                return 0;
            }
            if (msg == WM_NCLBUTTONDBLCLK) {
                if (wParam == HTCAPTION && customChrome && host != nullptr && host->cb.onCaptionDoubleClick) {
                    host->cb.onCaptionDoubleClick();
                }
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
            if (host != nullptr) {
                if (auto* slot = host->findSlot(hwnd); slot != nullptr && slot->originalWndProc != nullptr) {
                    return CallWindowProcW(slot->originalWndProc, hwnd, msg, wParam, lParam);
                }
            }
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        } catch (...) {
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        }
    }
};  // struct WindowHost::Impl

WindowHost::WindowHost() : impl_(std::make_unique<Impl>()) {}
WindowHost::~WindowHost() { detachAndDestroy(); }

void WindowHost::initOwner(const Rect& initialRect, WindowHostCallbacks callbacks) {
    impl_->cb = std::move(callbacks);

    HINSTANCE instance = GetModuleHandleW(nullptr);
    impl_->appIcons = win32_internal::loadAppIcons();

    // Give each WindowHost its own owner window class so GCLP_HICON / GCLP_HICONSM can be updated
    // independently per window (folder icon for Explorer windows, app icon for Image Viewers).
    impl_->ownerClassName = std::wstring(OWNER_WINDOW_CLASS) + L"_" +
            std::to_wstring(Impl::gNextOwnerClassId.fetch_add(1, std::memory_order_relaxed));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::ownerWindowProc;
    wc.hInstance = instance;
    wc.hIcon = impl_->appIcons.big.get();
    wc.hIconSm = impl_->appIcons.smallIcon.get();
    wc.lpszClassName = impl_->ownerClassName.c_str();
    RegisterClassExW(&wc);

    impl_->ownerHwnd = CreateWindowExW(
            WS_EX_APPWINDOW | WS_EX_LAYERED,
            impl_->ownerClassName.c_str(),
            L"epsydo",
            WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU,
            initialRect.x, initialRect.y, 1, 1,
            nullptr, nullptr, instance, impl_.get());
    if (impl_->ownerHwnd != nullptr) {
        Impl::gHwndToHost[impl_->ownerHwnd] = impl_.get();
        if (impl_->appIcons.big) {
            SendMessageW(impl_->ownerHwnd, WM_SETICON, ICON_BIG,
                    reinterpret_cast<LPARAM>(impl_->appIcons.big.get()));
        }
        if (impl_->appIcons.smallIcon) {
            SendMessageW(impl_->ownerHwnd, WM_SETICON, ICON_SMALL,
                    reinterpret_cast<LPARAM>(impl_->appIcons.smallIcon.get()));
        }
        const BOOL disableTransitions = TRUE;
        DwmSetWindowAttribute(impl_->ownerHwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                &disableTransitions, sizeof(disableTransitions));
        SetLayeredWindowAttributes(impl_->ownerHwnd, 0, 0, LWA_ALPHA);
    }
}

void WindowHost::attachSlot(const int slotIndex, GLFWwindow* window) {
    if (slotIndex < 0 || slotIndex >= 2 || window == nullptr) return;
    auto& slot = impl_->slots[slotIndex];
    slot.window = window;
    slot.hwnd = glfwGetWin32Window(window);
    if (slot.hwnd == nullptr) return;

    Impl::gHwndToHost[slot.hwnd] = impl_.get();
    if (impl_->appIcons.big) {
        SendMessageW(slot.hwnd, WM_SETICON, ICON_BIG,
                reinterpret_cast<LPARAM>(impl_->appIcons.big.get()));
    }
    if (impl_->appIcons.smallIcon) {
        SendMessageW(slot.hwnd, WM_SETICON, ICON_SMALL,
                reinterpret_cast<LPARAM>(impl_->appIcons.smallIcon.get()));
    }
    if (impl_->ownerHwnd != nullptr) {
        SetWindowLongPtrW(slot.hwnd, GWLP_HWNDPARENT, reinterpret_cast<LONG_PTR>(impl_->ownerHwnd));
        LONG_PTR exStyle = GetWindowLongPtrW(slot.hwnd, GWL_EXSTYLE);
        exStyle &= ~WS_EX_APPWINDOW;
        SetWindowLongPtrW(slot.hwnd, GWL_EXSTYLE, exStyle);
    }
    const BOOL disableTransitions = TRUE;
    DwmSetWindowAttribute(slot.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
            &disableTransitions, sizeof(disableTransitions));
    slot.originalWndProc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(slot.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(Impl::borderlessWindowProc)));
}

void WindowHost::detachAndDestroy() {
    if (!impl_) return;

    for (auto& slot : impl_->slots) {
        if (slot.hwnd != nullptr) {
            if (slot.originalWndProc != nullptr) {
                if (IsWindow(slot.hwnd)) {
                    SetWindowLongPtrW(slot.hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(slot.originalWndProc));
                }
                slot.originalWndProc = nullptr;
            }
            Impl::gHwndToHost.erase(slot.hwnd);
        }
        slot.window = nullptr;
        slot.hwnd = nullptr;
    }
    if (impl_->ownerHwnd != nullptr) {
        Impl::gHwndToHost.erase(impl_->ownerHwnd);
        DestroyWindow(impl_->ownerHwnd);
        impl_->ownerHwnd = nullptr;
    }
    if (!impl_->ownerClassName.empty()) {
        UnregisterClassW(impl_->ownerClassName.c_str(), GetModuleHandleW(nullptr));
        impl_->ownerClassName.clear();
    }
    impl_->customWindowIcons.big.reset();
    impl_->customWindowIcons.smallIcon.reset();
    impl_->appIcons.big.reset();
    impl_->appIcons.smallIcon.reset();
}

void* WindowHost::nativeSwapChainHandle(GLFWwindow* window) const {
    return static_cast<void*>(win32_internal::hwndOf(window));
}

void WindowHost::setTitle(const std::string& utf8Title) {
    const std::wstring wTitle = win32_internal::utf8ToWide(utf8Title.empty() ? "epsydo" : utf8Title);
    if (impl_->ownerHwnd != nullptr) {
        SetWindowTextW(impl_->ownerHwnd, wTitle.c_str());
    }
    for (const auto& slot : impl_->slots) {
        if (slot.hwnd != nullptr) {
            SetWindowTextW(slot.hwnd, wTitle.c_str());
        }
    }
}

void WindowHost::setWindowIconForPath(const std::filesystem::path& path, const bool isDirectory) {
    if (!impl_) return;
    if (impl_->hasAppliedWindowIcon &&
        impl_->lastIconIsDir == isDirectory &&
        impl_->lastIconPath == path) {
        return;
    }
    impl_->lastIconPath = path;
    impl_->lastIconIsDir = isDirectory;
    impl_->hasAppliedWindowIcon = true;

    win32_internal::AppIcons nextCustom = (!isDirectory && path.empty())
            ? win32_internal::AppIcons{}
            : win32_internal::loadPathWindowIcons(path, isDirectory);
    if (isDirectory && !nextCustom.big) {
        app_log::logError("setWindowIconForPath: failed to load folder icon");
    }

    HICON bigIcon = nextCustom.big ? nextCustom.big.get() : impl_->appIcons.big.get();
    HICON smallIcon = nextCustom.smallIcon ? nextCustom.smallIcon.get() : impl_->appIcons.smallIcon.get();

    // Store nextCustom BEFORE updating class/window icons so any synchronous WM_GETICON sees the new
    // handles, while keeping the previous icons alive until Windows switches over.
    win32_internal::AppIcons oldCustom = std::move(impl_->customWindowIcons);
    impl_->customWindowIcons = std::move(nextCustom);

    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        if (bigIcon != nullptr) {
            SetClassLongPtrW(impl_->ownerHwnd, GCLP_HICON, reinterpret_cast<LONG_PTR>(bigIcon));
        }
        if (smallIcon != nullptr) {
            SetClassLongPtrW(impl_->ownerHwnd, GCLP_HICONSM, reinterpret_cast<LONG_PTR>(smallIcon));
        }
    }

    auto applyIcons = [&](HWND hwnd) {
        if (hwnd == nullptr || !IsWindow(hwnd)) return;
        if (bigIcon != nullptr) {
            SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
        }
        if (smallIcon != nullptr) {
            SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
        }
    };

    applyIcons(impl_->ownerHwnd);
    for (const auto& slot : impl_->slots) {
        applyIcons(slot.hwnd);
    }
    if (impl_->shown && impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        SetWindowPos(impl_->ownerHwnd, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    (void)oldCustom;
}

void WindowHost::getClientSize(const int slotIndex, int& width, int& height) const {
    width = 0;
    height = 0;
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd != nullptr) {
        RECT client{};
        if (GetClientRect(hwnd, &client)) {
            width = client.right - client.left;
            height = client.bottom - client.top;
            return;
        }
    }
    if (impl_->slots[slotIndex].window != nullptr) {
        glfwGetFramebufferSize(impl_->slots[slotIndex].window, &width, &height);
    }
}

bool WindowHost::matchesWindowRect(const int slotIndex, const Rect& rect) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr) return false;
    RECT current{};
    if (!GetWindowRect(hwnd, &current)) return false;
    return current.left == rect.x && current.top == rect.y &&
           (current.right - current.left) == rect.width &&
           (current.bottom - current.top) == rect.height;
}

bool WindowHost::moveAndResizeSlot(
        const int slotIndex, const Rect& rect, const bool isHidden, bool& suppressResizeFlag) {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr || matchesWindowRect(slotIndex, rect)) return false;
    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOCOPYBITS;
    if (isHidden) flags |= SWP_NOREDRAW;
    suppressResizeFlag = true;
    SetWindowPos(hwnd, nullptr, rect.x, rect.y, rect.width, rect.height, flags);
    suppressResizeFlag = false;
    return true;
}

void WindowHost::applyClipRegion(const int slotIndex, const PixelRect& rect, const bool redraw) {
    if (slotIndex < 0 || slotIndex >= 2 || !rect.valid()) return;
    auto& slot = impl_->slots[slotIndex];
    if (slot.hwnd == nullptr || slot.clipRect == rect) return;
    win32_internal::UniqueRgn rgn(CreateRectRgn(rect.left, rect.top, rect.right, rect.bottom));
    if (rgn) {
        // SetWindowRgn takes ownership of the HRGN on success.
        if (SetWindowRgn(slot.hwnd, rgn.get(), redraw ? TRUE : FALSE) == 0) {
            return;
        }
        (void)rgn.release();
        slot.clipRect = rect;
    }
}

void WindowHost::clearClipRegion(const int slotIndex, const bool redraw) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    auto& slot = impl_->slots[slotIndex];
    if (slot.hwnd == nullptr || !slot.clipRect.valid()) return;
    SetWindowRgn(slot.hwnd, nullptr, redraw ? TRUE : FALSE);
    slot.clipRect = {};
}

bool WindowHost::hasClipRegion(const int slotIndex) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    return impl_->slots[slotIndex].clipRect.valid();
}

PixelRect WindowHost::clipRegion(const int slotIndex) const {
    if (slotIndex < 0 || slotIndex >= 2) return {};
    return impl_->slots[slotIndex].clipRect;
}

void WindowHost::waitVBlank() const {
    DwmFlush();
}

void WindowHost::revealFirstWindow(const int slotIndex) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    impl_->currentActiveSlot = slotIndex;
    auto& slot = impl_->slots[slotIndex];
    impl_->shown = true;
    if (slot.hwnd != nullptr && IsWindow(slot.hwnd)) {
        impl_->syncOwnerPositionToHwnd(slot.hwnd, /*onlyIfMonitorChanged=*/false);
    }
    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        SetWindowPos(impl_->ownerHwnd, HWND_TOP, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
        // Re-assert WM_SETICON after ownerHwnd becomes visible so Windows 11's XAML taskbar
        // latches the active folder/window icon on initial reveal.
        HICON bigIcon = impl_->customWindowIcons.big ? impl_->customWindowIcons.big.get() : impl_->appIcons.big.get();
        HICON smallIcon = impl_->customWindowIcons.smallIcon ? impl_->customWindowIcons.smallIcon.get() : impl_->appIcons.smallIcon.get();
        if (bigIcon != nullptr) {
            SendMessageW(impl_->ownerHwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon));
        }
        if (smallIcon != nullptr) {
            SendMessageW(impl_->ownerHwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
        }
    }
    if (slot.window != nullptr) {
        glfwShowWindow(slot.window);
    }
    if (slot.hwnd != nullptr && IsWindow(slot.hwnd)) {
        ShowWindow(slot.hwnd, SW_SHOW);
        SetWindowPos(slot.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        BringWindowToTop(slot.hwnd);
        SetForegroundWindow(slot.hwnd);
        // When launched from Windows Explorer (e.g. double-clicking an image), Explorer can
        // reclaim foreground lock while we decode & initialize Vulkan. Nudge Z-order above
        // non-topmost windows via HWND_TOPMOST -> HWND_NOTOPMOST so the new window never opens behind.
        if (GetForegroundWindow() != slot.hwnd) {
            SetWindowPos(slot.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            SetWindowPos(slot.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            BringWindowToTop(slot.hwnd);
            SetForegroundWindow(slot.hwnd);
        }
        SetFocus(slot.hwnd);
        UpdateWindow(slot.hwnd);
    }
}

void WindowHost::swapVisibleSlots(const int frontSlot, const int backSlot) {
    if (frontSlot < 0 || frontSlot >= 2 || backSlot < 0 || backSlot >= 2) return;
    HWND frontHwnd = impl_->slots[frontSlot].hwnd;
    HWND backHwnd = impl_->slots[backSlot].hwnd;
    const HWND fg = GetForegroundWindow();
    const HWND act = GetActiveWindow();
    const bool wasForeground =
            (frontHwnd != nullptr && (fg == frontHwnd || act == frontHwnd)) ||
            (impl_->ownerHwnd != nullptr && (fg == impl_->ownerHwnd || act == impl_->ownerHwnd));

    // Update currentActiveSlot first so any re-entrant ownerWindowProc activation targets backHwnd.
    impl_->currentActiveSlot = backSlot;
    impl_->syncOwnerPositionToHwnd(backHwnd, /*onlyIfMonitorChanged=*/false);
    DwmFlush();

    if (backHwnd != nullptr && IsWindow(backHwnd)) {
        if (wasForeground) {
            if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
                SetWindowPos(impl_->ownerHwnd, HWND_TOP, 0, 0, 0, 0,
                        SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
            }
            ShowWindow(backHwnd, SW_SHOW);
            SetWindowPos(backHwnd, HWND_TOP, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
            BringWindowToTop(backHwnd);
            // Within the same UI thread, SetActiveWindow transfers active ownership from frontHwnd
            // to backHwnd BEFORE hiding frontHwnd so Windows doesn't activate Explorer underneath.
            SetActiveWindow(backHwnd);
            SetForegroundWindow(backHwnd);
            SetFocus(backHwnd);
            UpdateWindow(backHwnd);
        } else {
            HWND insertAfter = HWND_TOP;
            if (frontHwnd != nullptr && IsWindow(frontHwnd)) {
                HWND prev = GetWindow(frontHwnd, GW_HWNDPREV);
                if (prev != nullptr && prev != backHwnd) {
                    insertAfter = prev;
                }
            }
            ShowWindow(backHwnd, SW_SHOWNOACTIVATE);
            SetWindowPos(backHwnd, insertAfter, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
            UpdateWindow(backHwnd);
        }
    }
    if (frontHwnd != nullptr && IsWindow(frontHwnd)) {
        SetWindowPos(frontHwnd, nullptr, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_HIDEWINDOW);
    }
    if (wasForeground && backHwnd != nullptr && IsWindow(backHwnd)) {
        // Ensure backHwnd stays on top & focused after frontHwnd is hidden.
        SetWindowPos(backHwnd, HWND_TOP, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        BringWindowToTop(backHwnd);
        SetActiveWindow(backHwnd);
        SetForegroundWindow(backHwnd);
        SetFocus(backHwnd);
    }
}

void WindowHost::hideAllSlots() {
    for (int i = 0; i < 2; i++) {
        HWND hwnd = impl_->slots[i].hwnd;
        if (hwnd != nullptr && IsWindow(hwnd)) {
            ShowWindow(hwnd, SW_HIDE);
        }
    }
    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        ShowWindow(impl_->ownerHwnd, SW_HIDE);
    }
    impl_->shown = false;
}

void WindowHost::focusSlot(const int slotIndex) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        if (IsIconic(impl_->ownerHwnd)) {
            ShowWindow(impl_->ownerHwnd, SW_RESTORE);
        }
        if (slotIndex == impl_->currentActiveSlot) {
            impl_->syncOwnerPositionToHwnd(hwnd, /*onlyIfMonitorChanged=*/true);
        }
        SetWindowPos(impl_->ownerHwnd, HWND_TOP, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    }
    if (hwnd != nullptr && IsWindow(hwnd)) {
        if (IsIconic(hwnd)) {
            ShowWindow(hwnd, SW_RESTORE);
        }
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        SetFocus(hwnd);
    }
}

void WindowHost::setRoundedCorners(const int slotIndex, const bool rounded) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr || !IsWindow(hwnd)) return;
    const DWORD pref = rounded ? DWMWCP_ROUND : DWMWCP_DONOTROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));
}

void WindowHost::minimizeWindow() {
    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        ShowWindow(impl_->ownerHwnd, SW_MINIMIZE);
    } else if (HWND hwnd = impl_->activeHwnd(); hwnd != nullptr && IsWindow(hwnd)) {
        ShowWindow(hwnd, SW_MINIMIZE);
    }
}

float WindowHost::windowDpiScale(const int slotIndex) const {
    HWND hwnd = (slotIndex >= 0 && slotIndex < 2) ? impl_->slots[slotIndex].hwnd : impl_->activeHwnd();
    if (hwnd != nullptr && IsWindow(hwnd)) {
        using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
        static auto getDpiFn = reinterpret_cast<GetDpiForWindowFn>(
                GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
        if (getDpiFn != nullptr) {
            const UINT dpi = getDpiFn(hwnd);
            if (dpi >= 96 && dpi <= 480) {
                return static_cast<float>(dpi) / 96.0f;
            }
        }
    }
    return 1.0f;
}

Rect WindowHost::monitorWorkAreaForSlot(const int slotIndex) const {
    Rect out{0, 0, 1920, 1080};
    HWND hwnd = (slotIndex >= 0 && slotIndex < 2) ? impl_->slots[slotIndex].hwnd : impl_->activeHwnd();
    HMONITOR mon = (hwnd != nullptr && IsWindow(hwnd))
            ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
            : MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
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

int WindowHost::doubleClickTimeMs() const {
    return static_cast<int>(GetDoubleClickTime());
}

void WindowHost::setCursorShape(const int activeSlot, const CursorShape shape) {
    if (impl_->cursorShape == shape) return;
    impl_->cursorShape = shape;
    if (impl_->cursorHidden) return;
    HWND hwnd = (activeSlot >= 0 && activeSlot < 2) ? impl_->slots[activeSlot].hwnd : impl_->activeHwnd();
    if (hwnd != nullptr && IsWindow(hwnd)) {
        POINT pt{};
        if (GetCursorPos(&pt) && WindowFromPoint(pt) == hwnd) {
            SetCursor(Impl::cursorHandleForShape(shape));
        }
    }
}

void WindowHost::resetCursorIdle(const int activeSlot, const bool unhide) {
    impl_->resetCursorIdle(activeSlot, unhide);
}

void WindowHost::updateCursorAutoHide(const int activeSlot, const bool allowHide) {
    HWND hwnd = (activeSlot >= 0 && activeSlot < 2) ? impl_->slots[activeSlot].hwnd : nullptr;
    if (!impl_->shown || !allowHide || hwnd == nullptr) {
        if (impl_->cursorHidden) {
            impl_->resetCursorIdle(activeSlot, true);
        }
        return;
    }
    POINT pt{};
    GetCursorPos(&pt);
    const auto now = std::chrono::steady_clock::now();
    if (pt.x != impl_->lastCursorPos.x || pt.y != impl_->lastCursorPos.y) {
        impl_->lastCursorPos = pt;
        impl_->lastCursorMoveTime = now;
        if (impl_->cursorHidden) {
            impl_->cursorHidden = false;
            HWND target = WindowFromPoint(pt);
            if (target != nullptr) {
                PostMessageW(target, WM_SETCURSOR,
                        reinterpret_cast<WPARAM>(target), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
            }
        }
        return;
    }
    if (!impl_->isPointOverImageBody(hwnd, pt)) {
        if (impl_->cursorHidden) impl_->cursorHidden = false;
        impl_->lastCursorMoveTime = now;
        return;
    }
    if (!impl_->cursorHidden && (now - impl_->lastCursorMoveTime) >= CURSOR_HIDE_DELAY) {
        impl_->cursorHidden = true;
        SetCursor(nullptr);
        HWND target = WindowFromPoint(pt);
        if (target != nullptr) {
            PostMessageW(target, WM_SETCURSOR,
                    reinterpret_cast<WPARAM>(target), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
        }
    }
}

bool WindowHost::screenToClient(
        const int slotIndex, const int screenX, const int screenY, int& clientX, int& clientY) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr) return false;
    POINT pt{screenX, screenY};
    if (!ScreenToClient(hwnd, &pt)) return false;
    clientX = pt.x;
    clientY = pt.y;
    return true;
}

bool WindowHost::clientToScreen(
        const int slotIndex, const int clientX, const int clientY, int& screenX, int& screenY) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr) return false;
    POINT pt{clientX, clientY};
    if (!ClientToScreen(hwnd, &pt)) return false;
    screenX = pt.x;
    screenY = pt.y;
    return true;
}

void WindowHost::setMouseCapture(const int slotIndex, const bool capture) {
    if (!capture) {
        if (GetCapture() != nullptr) {
            ReleaseCapture();
        }
        return;
    }
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd != nullptr && IsWindow(hwnd)) {
        SetCapture(hwnd);
    }
}

void WindowHost::setSlotPosition(const int slotIndex, const int x, const int y) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd != nullptr && IsWindow(hwnd)) {
        SetWindowPos(hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void WindowHost::beginWindowDrag(const int slotIndex) {
    if (slotIndex < 0 || slotIndex >= 2) return;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr || !IsWindow(hwnd)) return;
    if (GetCapture() != nullptr) {
        ReleaseCapture();
    }
    SendMessageW(hwnd, WM_SYSCOMMAND, SC_MOVE | HTCAPTION, 0);
}

bool WindowHost::isSlotTopmostAtScreenPoint(
        const int slotIndex, const int screenX, const int screenY) const {
    if (slotIndex < 0 || slotIndex >= 2) return false;
    HWND hwnd = impl_->slots[slotIndex].hwnd;
    if (hwnd == nullptr || !IsWindow(hwnd) || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return false;
    const POINT pt{screenX, screenY};
    HWND under = WindowFromPoint(pt);
    if (under == nullptr) return false;
    if (under == hwnd) return true;
    HWND root = GetAncestor(under, GA_ROOT);
    return root == hwnd;
}

int WindowHost::findTopmostHostAtPoint(
        const std::vector<const WindowHost*>& candidates,
        const WindowHost* excludeHost,
        const int screenX, const int screenY) {
    if (candidates.empty()) return -1;
    const POINT pt{screenX, screenY};
    for (HWND h = GetTopWindow(nullptr); h != nullptr; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        if (excludeHost != nullptr && excludeHost->impl_) {
            const auto& ex = *excludeHost->impl_;
            if (h == ex.ownerHwnd || h == ex.slots[0].hwnd || h == ex.slots[1].hwnd) {
                continue;
            }
        }
        // Skip transparent/layered 1x1 helper/owner windows that don't visually cover anything.
        RECT rc{};
        if (!GetWindowRect(h, &rc)) continue;
        if ((rc.right - rc.left) <= 2 || (rc.bottom - rc.top) <= 2) continue;
        if (!PtInRect(&rc, pt)) continue;

        // Skip click-through and fully transparent layered overlay windows.
        const LONG_PTR exStyle = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if ((exStyle & WS_EX_TRANSPARENT) != 0) {
            continue;
        }
        if ((exStyle & WS_EX_LAYERED) != 0) {
            BYTE alpha = 255;
            DWORD layerFlags = 0;
            if (GetLayeredWindowAttributes(h, nullptr, &alpha, &layerFlags) != 0 &&
                (layerFlags & LWA_ALPHA) != 0 && alpha == 0) {
                continue;
            }
        }

        // Skip cloaked Windows 11 UWP/system windows.
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
            continue;
        }

        for (size_t i = 0; i < candidates.size(); i++) {
            const WindowHost* cand = candidates[i];
            if (cand == nullptr || !cand->impl_) continue;
            if (h == cand->impl_->activeHwnd()) {
                return static_cast<int>(i);
            }
        }
        // Another application's visible window is directly under the cursor above our candidates.
        return -1;
    }
    return -1;
}

}  // namespace platform
