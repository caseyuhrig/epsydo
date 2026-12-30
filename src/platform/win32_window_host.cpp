#include "../platform.h"

#include <GLFW/glfw3.h>
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>

#include "win32_dialogs.h"
#include "win32_internal.h"
#include "win32_raii.h"

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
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
constexpr UINT CMD_RENAME = 1021;
constexpr UINT CMD_FAVORITES_FILTER = 1022;
constexpr UINT CMD_RESET_ZOOM = 1023;
constexpr UINT CMD_ROTATE_CW = 1024;
constexpr UINT CMD_ROTATE_CCW = 1025;
constexpr UINT CMD_FLIP_H = 1026;
constexpr UINT CMD_FLIP_V = 1027;
constexpr UINT CMD_TOGGLE_HUD = 1028;
constexpr UINT CMD_ANIM_PLAY_PAUSE = 1029;
constexpr UINT CMD_SLIDESHOW_TOGGLE = 1030;
constexpr UINT CMD_SLIDESHOW_2S = 1031;
constexpr UINT CMD_SLIDESHOW_4S = 1032;
constexpr UINT CMD_SLIDESHOW_6S = 1033;
constexpr UINT CMD_SLIDESHOW_10S = 1034;
constexpr UINT CMD_SLIDESHOW_SHUFFLE = 1035;
constexpr UINT CMD_TOGGLE_MINIMAL_MODE = 1036;
constexpr UINT CMD_TOGGLE_FILENAMES = 1037;
constexpr UINT CMD_SORT_ASCENDING = 1038;
constexpr UINT CMD_SORT_DESCENDING = 1039;
constexpr UINT CMD_OPEN_IN_NEW_WINDOW = 1040;
constexpr UINT CMD_OPEN_IN_NEW_TAB = 1041;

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
    win32_internal::AppIcons appIcons;
    win32_internal::AppIcons customWindowIcons;
    std::filesystem::path lastIconPath;
    bool lastIconIsDir = false;
    bool hasAppliedWindowIcon = false;

    // Cursor auto-hide & shape state.
    POINT lastCursorPos{};
    std::chrono::steady_clock::time_point lastCursorMoveTime{};
    bool cursorHidden = false;
    bool contextMenuOpen = false;
    CursorShape cursorShape = CursorShape::Arrow;

    // Auxiliary native windows.
    win32_internal::NativeMetadataWindow metadataWindow;
    win32_internal::NativeProgressDialog progressDialog;

    static HCURSOR cursorHandleForShape(const CursorShape shape) {
        switch (shape) {
            case CursorShape::Hand:
                return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_HAND));
            case CursorShape::ResizeEW:
                return LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_SIZEWE));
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
    inline static int gHostRefCount = 0;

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
        if (msg == WM_CLOSE) {
            if (host != nullptr) {
                if (host->cb.isTransferInProgress && host->cb.isTransferInProgress()) {
                    host->progressDialog.flashAttention();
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
            const bool transferActive = host != nullptr && host->cb.isTransferInProgress &&
                    host->cb.isTransferInProgress();
            const bool thumbMode = host != nullptr && host->cb.isThumbnailMode &&
                    host->cb.isThumbnailMode();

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
            if (msg == WM_CLOSE && transferActive) {
                host->progressDialog.flashAttention();
                return 0;
            }
            if (msg == WM_NCHITTEST) {
                if (host != nullptr && host->cb.isMonitorBackdropActive &&
                    host->cb.isMonitorBackdropActive()) {
                    return HTCLIENT;
                }
                const int x = static_cast<int>(static_cast<short>(LOWORD(lParam)));
                const int y = static_cast<int>(static_cast<short>(HIWORD(lParam)));

                if (thumbMode && host->cb.hitTestExplorerChrome) {
                    POINT clientPt{x, y};
                    if (ScreenToClient(hwnd, &clientPt)) {
                        const ChromeHit hit = host->cb.hitTestExplorerChrome(clientPt.x, clientPt.y);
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

                if (host != nullptr && host->cb.isImageZoomed && host->cb.isImageZoomed()) {
                    return HTCLIENT;
                }
                return HTCAPTION;
            }
            if (msg == WM_NCLBUTTONDOWN) {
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
            if (msg == WM_SETCURSOR && host != nullptr && !host->contextMenuOpen) {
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
                if (host->cursorHidden && !thumbMode) {
                    if (hit == HTCLIENT || hit == HTCAPTION) {
                        SetCursor(nullptr);
                        return TRUE;
                    }
                } else if (hit == HTCLIENT && thumbMode) {
                    SetCursor(Impl::cursorHandleForShape(host->cursorShape));
                    return TRUE;
                }
            }
            if ((msg == WM_XBUTTONDOWN || msg == WM_NCXBUTTONDOWN) && host != nullptr && !transferActive) {
                const WORD btn = GET_XBUTTON_WPARAM(wParam);
                if (btn == XBUTTON1 || btn == XBUTTON2) {
                    return TRUE;
                }
            }
            if ((msg == WM_XBUTTONUP || msg == WM_NCXBUTTONUP) && host != nullptr && !transferActive) {
                const WORD btn = GET_XBUTTON_WPARAM(wParam);
                if (btn == XBUTTON1) {
                    if (host->cb.onParentFolderRequested) host->cb.onParentFolderRequested();
                    return TRUE;
                }
                if (btn == XBUTTON2) {
                    if (host->cb.onForwardNavRequested) host->cb.onForwardNavRequested();
                    return TRUE;
                }
            }
            if (msg == WM_APPCOMMAND && host != nullptr && !transferActive) {
                const WORD cmd = GET_APPCOMMAND_LPARAM(lParam);
                if (cmd == APPCOMMAND_BROWSER_BACKWARD) {
                    if (host->cb.onParentFolderRequested) host->cb.onParentFolderRequested();
                    return TRUE;
                }
                if (cmd == APPCOMMAND_BROWSER_FORWARD) {
                    if (host->cb.onForwardNavRequested) host->cb.onForwardNavRequested();
                    return TRUE;
                }
            }
            if (msg == WM_KEYDOWN && host != nullptr && !transferActive) {
                if (wParam == VK_BROWSER_BACK) {
                    if (host->cb.onParentFolderRequested) host->cb.onParentFolderRequested();
                    return 0;
                }
                if (wParam == VK_BROWSER_FORWARD) {
                    if (host->cb.onForwardNavRequested) host->cb.onForwardNavRequested();
                    return 0;
                }
            }
            if (msg == WM_NCRBUTTONDOWN) {
                return 0;
            }
            if ((msg == WM_NCRBUTTONUP || msg == WM_RBUTTONUP) && transferActive) {
                return 0;
            }
            if (msg == WM_NCRBUTTONUP || msg == WM_RBUTTONUP) {
                if (host != nullptr && host->cb.onContextMenuRequested) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    host->cb.onContextMenuRequested(pt.x, pt.y);
                }
                return 0;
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
                if (wParam == HTCAPTION && thumbMode && host != nullptr && host->cb.onCaptionDoubleClick) {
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
    Impl::gHostRefCount++;

    HINSTANCE instance = GetModuleHandleW(nullptr);
    impl_->appIcons = win32_internal::loadAppIcons();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::ownerWindowProc;
    wc.hInstance = instance;
    wc.hIcon = impl_->appIcons.big.get();
    wc.hIconSm = impl_->appIcons.smallIcon.get();
    wc.lpszClassName = OWNER_WINDOW_CLASS;
    RegisterClassExW(&wc);

    impl_->ownerHwnd = CreateWindowExW(
            WS_EX_APPWINDOW | WS_EX_LAYERED,
            OWNER_WINDOW_CLASS,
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
    impl_->progressDialog.close();
    impl_->metadataWindow.close(/*invokeCloseCallback=*/false);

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
        if (--Impl::gHostRefCount <= 0) {
            Impl::gHostRefCount = 0;
            win32_internal::Win32WindowBase::unregisterWindowClass(
                    win32_internal::NativeProgressDialog::kWindowClass);
            win32_internal::Win32WindowBase::unregisterWindowClass(
                    win32_internal::NativeMetadataWindow::kWindowClass);
            UnregisterClassW(OWNER_WINDOW_CLASS, GetModuleHandleW(nullptr));
        }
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

    win32_internal::AppIcons nextCustom = path.empty()
            ? win32_internal::AppIcons{}
            : win32_internal::loadCustomPathIcons(path, isDirectory);

    HICON bigIcon = nextCustom.big ? nextCustom.big.get() : impl_->appIcons.big.get();
    HICON smallIcon = nextCustom.smallIcon ? nextCustom.smallIcon.get() : impl_->appIcons.smallIcon.get();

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

    // Release previous custom HICONs only after WM_SETICON has switched Windows to the new handles.
    impl_->customWindowIcons = std::move(nextCustom);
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
    if (slot.hwnd != nullptr && IsWindow(slot.hwnd)) {
        impl_->syncOwnerPositionToHwnd(slot.hwnd, /*onlyIfMonitorChanged=*/false);
    }
    if (impl_->ownerHwnd != nullptr && IsWindow(impl_->ownerHwnd)) {
        SetWindowPos(impl_->ownerHwnd, HWND_TOP, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW | SWP_NOACTIVATE);
    }
    if (slot.window != nullptr) {
        glfwShowWindow(slot.window);
    }
    if (slot.hwnd != nullptr && IsWindow(slot.hwnd)) {
        ShowWindow(slot.hwnd, SW_SHOW);
        SetWindowPos(slot.hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        BringWindowToTop(slot.hwnd);
        SetForegroundWindow(slot.hwnd);
        SetFocus(slot.hwnd);
        UpdateWindow(slot.hwnd);
    }
    impl_->shown = true;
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

void WindowHost::setContextMenuOpen(const bool open) {
    impl_->contextMenuOpen = open;
}

void WindowHost::setCursorShape(const int activeSlot, const CursorShape shape) {
    if (impl_->cursorShape == shape) return;
    impl_->cursorShape = shape;
    if (impl_->cursorHidden || impl_->contextMenuOpen) return;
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
    if (!impl_->shown || !allowHide || impl_->contextMenuOpen || hwnd == nullptr) {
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
            if (h == ex.ownerHwnd || h == ex.slots[0].hwnd || h == ex.slots[1].hwnd ||
                h == ex.metadataWindow.hwnd() || h == ex.progressDialog.hwnd()) {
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

MenuAction WindowHost::showContextMenu(
        const int activeSlot, const int screenX, const int screenY, const ContextMenuState& s) {
    if (activeSlot < 0 || activeSlot >= 2) return MenuAction::None;
    HWND hwnd = impl_->slots[activeSlot].hwnd;
    if (hwnd == nullptr) return MenuAction::None;

    const UINT itemFlags = MF_STRING | (s.hasItem ? MF_ENABLED : MF_GRAYED);
    const UINT fileFlags = MF_STRING | (s.hasImage ? MF_ENABLED : MF_GRAYED);
    const UINT infoFlags = MF_STRING | (s.hasImage ? MF_ENABLED : MF_GRAYED) |
            (s.infoOpen ? MF_CHECKED : MF_UNCHECKED);
    const UINT favFlags = MF_STRING | (s.hasImage ? MF_ENABLED : MF_GRAYED) |
            (s.isFavorite ? MF_CHECKED : MF_UNCHECKED);
    const UINT folderFavFlags = MF_STRING | (s.hasFolderFavorites ? MF_ENABLED : MF_GRAYED);
    const UINT favFilterFlags = MF_STRING |
            ((s.thumbnailMode && (s.hasFolderFavorites || s.favoritesFilterActive)) ? MF_ENABLED : MF_GRAYED) |
            (s.favoritesFilterActive ? MF_CHECKED : MF_UNCHECKED);
    const UINT checkDupFlags = MF_STRING | (s.canCheckDuplicates ? MF_ENABLED : MF_GRAYED);
    const UINT thumbFlags = MF_STRING | (s.hasThumbItems ? MF_ENABLED : MF_GRAYED) |
            (s.thumbnailMode ? MF_CHECKED : MF_UNCHECKED);
    const UINT minimalFlags = MF_STRING | (s.thumbnailMode ? MF_ENABLED : MF_GRAYED) |
            (s.thumbnailMode && s.minimalMode ? MF_CHECKED : MF_UNCHECKED);
    const UINT filenamesFlags = MF_STRING | (s.thumbnailMode ? MF_ENABLED : MF_GRAYED) |
            (s.thumbnailMode && s.showFilenames ? MF_CHECKED : MF_UNCHECKED);
    const UINT parentFlags = MF_STRING | (s.hasParentFolder ? MF_ENABLED : MF_GRAYED);
    const UINT blackBgFlags = MF_STRING | (s.blackBackgroundEnabled ? MF_ENABLED : MF_GRAYED) |
            (s.blackBackgroundChecked ? MF_CHECKED : MF_UNCHECKED);
    const UINT hudFlags = MF_STRING | (s.hudPinned ? MF_CHECKED : MF_UNCHECKED);
    const UINT sizePopupFlags = MF_POPUP | (s.hasFolderImages ? MF_ENABLED : MF_GRAYED);
    const UINT transformPopupFlags = MF_POPUP | (s.canTransform ? MF_ENABLED : MF_GRAYED);
    const UINT slideshowPopupFlags = MF_POPUP | (s.hasFolderImages ? MF_ENABLED : MF_GRAYED);
    const UINT resetZoomFlags = MF_STRING | (s.isZoomed ? MF_ENABLED : MF_GRAYED);

    const UINT activeSizeCmd = (s.activeSizeMode == 1)
            ? CMD_SIZE_FULLSCREEN
            : (s.activeSizeMode == 2 ? CMD_SIZE_ACTUAL : CMD_SIZE_FIT80);
    const UINT activeSortCmd = (s.activeSortMode == 0) ? CMD_SORT_LAST_MODIFIED : CMD_SORT_NAME;
    const UINT activeIntervalCmd = (s.slideshowIntervalMs <= 2500) ? CMD_SLIDESHOW_2S
            : (s.slideshowIntervalMs <= 5000 ? CMD_SLIDESHOW_4S
            : (s.slideshowIntervalMs <= 8000 ? CMD_SLIDESHOW_6S : CMD_SLIDESHOW_10S));

    win32_internal::UniqueMenu menu(CreatePopupMenu());
    if (!menu) return MenuAction::None;

    AppendMenuW(menu.get(), itemFlags, CMD_COPY_FILENAME, L"Copy Filename");
    AppendMenuW(menu.get(), itemFlags, CMD_COPY_PATH, L"Copy Path\tCtrl+Shift+C");
    AppendMenuW(menu.get(), fileFlags, CMD_COPY_IMAGE, L"Copy Image\tCtrl+C");
    AppendMenuW(menu.get(), itemFlags, CMD_OPEN_FOLDER, L"Open in System Explorer");
    AppendMenuW(menu.get(), (s.selectedCount > 1) ? (MF_STRING | MF_GRAYED) : itemFlags, CMD_RENAME, L"Rename...\tF2");
    AppendMenuW(menu.get(), infoFlags, CMD_IMAGE_INFO, L"Image Info\tI");
    const std::wstring deleteLabel = (s.selectedCount > 1)
            ? L"Delete " + std::to_wstring(s.selectedCount) + L" Items\tDel" : L"Delete\tDel";
    AppendMenuW(menu.get(), itemFlags, CMD_DELETE, deleteLabel.c_str());
    AppendMenuW(menu.get(), checkDupFlags, CMD_CHECK_DUPLICATES, L"Check for Duplicates");
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), favFlags, CMD_TOGGLE_FAVORITE, L"Favorite\tSpace");
    AppendMenuW(menu.get(), folderFavFlags, CMD_PREV_FAVORITE, L"Previous Favorite\t[");
    AppendMenuW(menu.get(), folderFavFlags, CMD_NEXT_FAVORITE, L"Next Favorite\t]");
    AppendMenuW(menu.get(), favFilterFlags, CMD_FAVORITES_FILTER, L"Favorites Only\tF");
    AppendMenuW(menu.get(), folderFavFlags, CMD_MOVE_FAVORITES, L"Move Favorites\tM");
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), thumbFlags, CMD_THUMBNAILS, L"Thumbnails\tT");
    AppendMenuW(menu.get(), minimalFlags, CMD_TOGGLE_MINIMAL_MODE, L"Minimal Mode\tN");
    AppendMenuW(menu.get(), filenamesFlags, CMD_TOGGLE_FILENAMES, L"Show Filenames\tC");
    AppendMenuW(menu.get(), parentFlags, CMD_PARENT_FOLDER, L"Parent Folder\tBackspace");
    if (win32_internal::UniqueMenu sizeMenu(CreatePopupMenu()); sizeMenu) {
        AppendMenuW(sizeMenu.get(), MF_STRING, CMD_SIZE_FIT80, L"Fit 80%");
        AppendMenuW(sizeMenu.get(), MF_STRING, CMD_SIZE_FULLSCREEN, L"Fullscreen");
        AppendMenuW(sizeMenu.get(), MF_STRING, CMD_SIZE_ACTUAL, L"Actual Size");
        AppendMenuW(sizeMenu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(sizeMenu.get(), resetZoomFlags, CMD_RESET_ZOOM, L"Reset Zoom\t0");
        if (!s.thumbnailMode) {
            CheckMenuRadioItem(sizeMenu.get(), CMD_SIZE_FIT80, CMD_SIZE_ACTUAL, activeSizeCmd, MF_BYCOMMAND);
        }
        if (AppendMenuW(menu.get(), sizePopupFlags, reinterpret_cast<UINT_PTR>(sizeMenu.get()), L"View Size\tF11")) {
            (void)sizeMenu.release();
        }
    }
    if (win32_internal::UniqueMenu transformMenu(CreatePopupMenu()); transformMenu) {
        AppendMenuW(transformMenu.get(), MF_STRING, CMD_ROTATE_CW, L"Rotate 90\x00B0 CW\tR");
        AppendMenuW(transformMenu.get(), MF_STRING, CMD_ROTATE_CCW, L"Rotate 90\x00B0 CCW\tShift+R");
        AppendMenuW(transformMenu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(transformMenu.get(), MF_STRING, CMD_FLIP_H, L"Flip Horizontal\tH");
        AppendMenuW(transformMenu.get(), MF_STRING, CMD_FLIP_V, L"Flip Vertical\tV");
        if (AppendMenuW(menu.get(), transformPopupFlags, reinterpret_cast<UINT_PTR>(transformMenu.get()), L"Transform")) {
            (void)transformMenu.release();
        }
    }
    if (s.isAnimated && !s.thumbnailMode) {
        AppendMenuW(menu.get(), MF_STRING, CMD_ANIM_PLAY_PAUSE,
                s.animPaused ? L"Resume Animation\tK" : L"Pause Animation\tK");
    }
    if (win32_internal::UniqueMenu slideMenu(CreatePopupMenu()); slideMenu) {
        AppendMenuW(slideMenu.get(), MF_STRING | (s.slideshowActive ? MF_CHECKED : MF_UNCHECKED),
                CMD_SLIDESHOW_TOGGLE, s.slideshowActive ? L"Stop Slideshow\tP" : L"Start Slideshow\tP");
        AppendMenuW(slideMenu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(slideMenu.get(), MF_STRING, CMD_SLIDESHOW_2S, L"2 Seconds");
        AppendMenuW(slideMenu.get(), MF_STRING, CMD_SLIDESHOW_4S, L"4 Seconds");
        AppendMenuW(slideMenu.get(), MF_STRING, CMD_SLIDESHOW_6S, L"6 Seconds");
        AppendMenuW(slideMenu.get(), MF_STRING, CMD_SLIDESHOW_10S, L"10 Seconds");
        CheckMenuRadioItem(slideMenu.get(), CMD_SLIDESHOW_2S, CMD_SLIDESHOW_10S, activeIntervalCmd, MF_BYCOMMAND);
        AppendMenuW(slideMenu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(slideMenu.get(), MF_STRING | (s.slideshowShuffle ? MF_CHECKED : MF_UNCHECKED),
                CMD_SLIDESHOW_SHUFFLE, L"Shuffle");
        if (AppendMenuW(menu.get(), slideshowPopupFlags, reinterpret_cast<UINT_PTR>(slideMenu.get()), L"Slideshow\tP")) {
            (void)slideMenu.release();
        }
    }
    AppendMenuW(menu.get(), blackBgFlags, CMD_BLACK_BACKGROUND, L"Black Background\tB");
    AppendMenuW(menu.get(), hudFlags, CMD_TOGGLE_HUD, L"Status Overlay\tTab");
    if (win32_internal::UniqueMenu sortMenu(CreatePopupMenu()); sortMenu) {
        AppendMenuW(sortMenu.get(), MF_STRING, CMD_SORT_LAST_MODIFIED, L"Last Modified");
        AppendMenuW(sortMenu.get(), MF_STRING, CMD_SORT_NAME, L"Name");
        CheckMenuRadioItem(sortMenu.get(), CMD_SORT_LAST_MODIFIED, CMD_SORT_NAME, activeSortCmd, MF_BYCOMMAND);
        AppendMenuW(sortMenu.get(), MF_SEPARATOR, 0, nullptr);
        AppendMenuW(sortMenu.get(), MF_STRING, CMD_SORT_ASCENDING, L"Ascending");
        AppendMenuW(sortMenu.get(), MF_STRING, CMD_SORT_DESCENDING, L"Descending");
        CheckMenuRadioItem(sortMenu.get(), CMD_SORT_ASCENDING, CMD_SORT_DESCENDING,
                s.sortAscending ? CMD_SORT_ASCENDING : CMD_SORT_DESCENDING, MF_BYCOMMAND);
        if (AppendMenuW(menu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(sortMenu.get()), L"Sort\tS")) {
            (void)sortMenu.release();
        }
    }
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), MF_STRING, CMD_QUIT, L"Quit\tAlt+F4");

    impl_->contextMenuOpen = true;
    impl_->resetCursorIdle(activeSlot, true);
    SetForegroundWindow(hwnd);
    const UINT chosen = static_cast<UINT>(TrackPopupMenu(
            menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
            screenX, screenY, 0, hwnd, nullptr));
    menu.reset();
    impl_->contextMenuOpen = false;
    impl_->resetCursorIdle(activeSlot, true);

    switch (chosen) {
        case CMD_COPY_FILENAME: return MenuAction::CopyFilename;
        case CMD_COPY_PATH: return MenuAction::CopyPath;
        case CMD_COPY_IMAGE: return MenuAction::CopyImage;
        case CMD_OPEN_FOLDER: return MenuAction::OpenFolder;
        case CMD_RENAME: return MenuAction::Rename;
        case CMD_IMAGE_INFO: return MenuAction::ImageInfo;
        case CMD_DELETE: return MenuAction::Delete;
        case CMD_CHECK_DUPLICATES: return MenuAction::CheckDuplicates;
        case CMD_TOGGLE_FAVORITE: return MenuAction::ToggleFavorite;
        case CMD_PREV_FAVORITE: return MenuAction::PrevFavorite;
        case CMD_NEXT_FAVORITE: return MenuAction::NextFavorite;
        case CMD_FAVORITES_FILTER: return MenuAction::FavoritesFilter;
        case CMD_MOVE_FAVORITES: return MenuAction::MoveFavorites;
        case CMD_THUMBNAILS: return MenuAction::Thumbnails;
        case CMD_TOGGLE_MINIMAL_MODE: return MenuAction::ToggleMinimalMode;
        case CMD_TOGGLE_FILENAMES: return MenuAction::ToggleFilenames;
        case CMD_PARENT_FOLDER: return MenuAction::ParentFolder;
        case CMD_SIZE_FIT80: return MenuAction::SizeFit80;
        case CMD_SIZE_FULLSCREEN: return MenuAction::SizeFullscreen;
        case CMD_SIZE_ACTUAL: return MenuAction::SizeActual;
        case CMD_RESET_ZOOM: return MenuAction::ResetZoom;
        case CMD_ROTATE_CW: return MenuAction::RotateCW;
        case CMD_ROTATE_CCW: return MenuAction::RotateCCW;
        case CMD_FLIP_H: return MenuAction::FlipHorizontal;
        case CMD_FLIP_V: return MenuAction::FlipVertical;
        case CMD_BLACK_BACKGROUND: return MenuAction::BlackBackground;
        case CMD_TOGGLE_HUD: return MenuAction::ToggleHud;
        case CMD_ANIM_PLAY_PAUSE: return MenuAction::AnimPlayPause;
        case CMD_SLIDESHOW_TOGGLE: return MenuAction::SlideshowToggle;
        case CMD_SLIDESHOW_2S: return MenuAction::SlideshowInterval2s;
        case CMD_SLIDESHOW_4S: return MenuAction::SlideshowInterval4s;
        case CMD_SLIDESHOW_6S: return MenuAction::SlideshowInterval6s;
        case CMD_SLIDESHOW_10S: return MenuAction::SlideshowInterval10s;
        case CMD_SLIDESHOW_SHUFFLE: return MenuAction::SlideshowShuffle;
        case CMD_SORT_LAST_MODIFIED: return MenuAction::SortLastModified;
        case CMD_SORT_NAME: return MenuAction::SortName;
        case CMD_SORT_ASCENDING: return MenuAction::SortAscending;
        case CMD_SORT_DESCENDING: return MenuAction::SortDescending;
        case CMD_QUIT: return MenuAction::Quit;
        default: return MenuAction::None;
    }
}

MenuAction WindowHost::showFolderContextMenu(
        const int activeSlot, const int screenX, const int screenY, const FolderContextMenuState& s) {
    if (activeSlot < 0 || activeSlot >= 2) return MenuAction::None;
    HWND hwnd = impl_->slots[activeSlot].hwnd;
    if (hwnd == nullptr) return MenuAction::None;

    win32_internal::UniqueMenu menu(CreatePopupMenu());
    if (!menu) return MenuAction::None;

    AppendMenuW(menu.get(), MF_STRING, CMD_OPEN_IN_NEW_WINDOW, L"Open Folder");
    AppendMenuW(menu.get(), MF_STRING, CMD_OPEN_IN_NEW_TAB, L"Open in New Tab");
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), MF_STRING, CMD_COPY_FILENAME, L"Copy Folder Name");
    AppendMenuW(menu.get(), MF_STRING, CMD_COPY_PATH, L"Copy Path");
    if (s.canRename || s.canDelete) {
        AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        const UINT renameFlags = MF_STRING | ((s.canRename && s.selectedCount <= 1) ? MF_ENABLED : MF_GRAYED);
        const UINT deleteFlags = MF_STRING | (s.canDelete ? MF_ENABLED : MF_GRAYED);
        AppendMenuW(menu.get(), renameFlags, CMD_RENAME, L"Rename...\tF2");
        const std::wstring deleteLabel = (s.selectedCount > 1)
                ? L"Delete " + std::to_wstring(s.selectedCount) + L" Items\tDel"
                : L"Delete\tDel";
        AppendMenuW(menu.get(), deleteFlags, CMD_DELETE, deleteLabel.c_str());
    }
    AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu.get(), MF_STRING, CMD_OPEN_FOLDER, L"Open in System Explorer");

    impl_->contextMenuOpen = true;
    impl_->resetCursorIdle(activeSlot, true);
    SetForegroundWindow(hwnd);
    const UINT chosen = static_cast<UINT>(TrackPopupMenu(
            menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
            screenX, screenY, 0, hwnd, nullptr));
    menu.reset();
    impl_->contextMenuOpen = false;
    impl_->resetCursorIdle(activeSlot, true);

    switch (chosen) {
        case CMD_OPEN_IN_NEW_WINDOW: return MenuAction::OpenInNewWindow;
        case CMD_OPEN_IN_NEW_TAB: return MenuAction::OpenInNewTab;
        case CMD_COPY_FILENAME: return MenuAction::CopyFilename;
        case CMD_COPY_PATH: return MenuAction::CopyPath;
        case CMD_RENAME: return MenuAction::Rename;
        case CMD_DELETE: return MenuAction::Delete;
        case CMD_OPEN_FOLDER: return MenuAction::OpenFolder;
        default: return MenuAction::None;
    }
}

bool WindowHost::isMetadataWindowOpen() const {
    return impl_->metadataWindow.isOpen();
}

void WindowHost::openMetadataWindow(
        const Rect& monitorRect, const std::string& title, const std::string& text) {
    const bool wasOpen = impl_->metadataWindow.isOpen();
    impl_->metadataWindow.open(
            impl_->ownerHwnd,
            impl_->appIcons.big.get(),
            impl_->appIcons.smallIcon.get(),
            monitorRect,
            title,
            text,
            [impl = impl_.get()]() {
                impl->focusSlotIfShown(impl->currentActiveSlot);
            });
    if (!wasOpen) {
        impl_->resetCursorIdle(impl_->currentActiveSlot, true);
    }
}

void WindowHost::updateMetadataWindow(const std::string& title, const std::string& text) {
    impl_->metadataWindow.update(title, text);
}

void WindowHost::closeMetadataWindow(const int activeSlotToFocus) {
    if (!impl_->metadataWindow.isOpen()) return;
    impl_->metadataWindow.close(/*invokeCloseCallback=*/false);
    impl_->focusSlotIfShown(activeSlotToFocus);
}

void WindowHost::openProgressDialog(
        const Rect& monitorRect, const std::string& title, const size_t totalSteps,
        std::atomic<bool>& cancelFlag) {
    impl_->progressDialog.open(
            impl_->ownerHwnd,
            impl_->appIcons.big.get(),
            impl_->appIcons.smallIcon.get(),
            monitorRect,
            title,
            totalSteps,
            cancelFlag);
}

void WindowHost::updateProgressDialog(const std::string& statusText, const int pos0ToTotalTimes1000) {
    impl_->progressDialog.update(statusText, pos0ToTotalTimes1000);
}

void WindowHost::bringProgressDialogToFront() {
    impl_->progressDialog.bringToFront();
}

void WindowHost::closeProgressDialog() {
    impl_->progressDialog.close();
}

void WindowHost::pumpDialogEvents(const int waitMs) {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            impl_->progressDialog.requestCancel();
            PostQuitMessage(static_cast<int>(msg.wParam));
            return;
        }
        if (impl_->progressDialog.isDialogMessage(msg)) {
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (waitMs > 0) {
        MsgWaitForMultipleObjects(0, nullptr, FALSE, static_cast<DWORD>(waitMs), QS_ALLINPUT);
    }
}

}  // namespace platform
