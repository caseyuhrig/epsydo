#include "win32_dialogs.h"

#include <windows.h>
#include <commctrl.h>

#include <algorithm>
#include <utility>

namespace platform::win32_internal {

namespace {

constexpr UINT_PTR kMetadataEditSubclassId = 1;
constexpr int kProgressLabelId = 2001;
constexpr int kProgressBarId = 2002;
constexpr int kProgressCancelId = 2003;

}  // namespace

// ---- Win32WindowBase ----

Win32WindowBase::~Win32WindowBase() {
    destroyWindow();
}

bool Win32WindowBase::ensureWindowClassRegistered(
        const wchar_t* className,
        HICON iconBig,
        HICON iconSmall,
        HBRUSH backgroundBrush) {
    if (className == nullptr || *className == L'\0') return false;
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW existing{};
    existing.cbSize = sizeof(existing);
    if (GetClassInfoExW(instance, className, &existing) != 0) {
        return true;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &Win32WindowBase::staticWndProc;
    wc.hInstance = instance;
    wc.hIcon = iconBig;
    wc.hIconSm = iconSmall;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = backgroundBrush;
    wc.lpszClassName = className;
    return RegisterClassExW(&wc) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

void Win32WindowBase::unregisterWindowClass(const wchar_t* className) {
    if (className == nullptr || *className == L'\0') return;
    UnregisterClassW(className, GetModuleHandleW(nullptr));
}

bool Win32WindowBase::createWindow(
        const DWORD exStyle,
        const wchar_t* className,
        const wchar_t* title,
        const DWORD style,
        const int x,
        const int y,
        const int width,
        const int height,
        HWND ownerHwnd,
        HICON iconBig,
        HICON iconSmall,
        HBRUSH backgroundBrush) {
    if (!ensureWindowClassRegistered(className, iconBig, iconSmall, backgroundBrush)) {
        return false;
    }

    darkMode_ = isSystemDarkMode();
    HINSTANCE instance = GetModuleHandleW(nullptr);
    HWND created = CreateWindowExW(
            exStyle,
            className,
            title != nullptr ? title : L"",
            style,
            x, y, width, height,
            ownerHwnd,
            nullptr,
            instance,
            static_cast<Win32WindowBase*>(this));
    if (created == nullptr) {
        hwnd_ = nullptr;
        return false;
    }
    hwnd_ = created;

    applyImmersiveDarkTitleBar(hwnd_, darkMode_);
    if (iconBig != nullptr) {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(iconBig));
    }
    if (iconSmall != nullptr) {
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(iconSmall));
    }
    return true;
}

void Win32WindowBase::destroyWindow() {
    HWND h = std::exchange(hwnd_, nullptr);
    if (h != nullptr && IsWindow(h)) {
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        DestroyWindow(h);
    }
}

UniqueFont Win32WindowBase::createDpiFont(
        const int pointSize,
        const wchar_t* faceName,
        const DWORD pitchAndFamily,
        const int weight) const {
    return createDpiGuiFont(hwnd_, pointSize, faceName, pitchAndFamily, weight);
}

LRESULT Win32WindowBase::handleMessage(const UINT msg, const WPARAM wParam, const LPARAM lParam) {
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void Win32WindowBase::onThemeChanged(bool) {}

LRESULT CALLBACK Win32WindowBase::staticWndProc(
        HWND hwnd, const UINT msg, const WPARAM wParam, const LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        if (cs != nullptr && cs->lpCreateParams != nullptr) {
            auto* self = static_cast<Win32WindowBase*>(cs->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
    }

    auto* self = reinterpret_cast<Win32WindowBase*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        if (msg == WM_SETTINGCHANGE) {
            const bool nowDark = isSystemDarkMode();
            if (nowDark != self->darkMode_) {
                self->darkMode_ = nowDark;
                applyImmersiveDarkTitleBar(hwnd, nowDark);
                self->onThemeChanged(nowDark);
            }
        }
        if (msg == WM_NCDESTROY) {
            const LRESULT res = self->handleMessage(msg, wParam, lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->hwnd_ = nullptr;
            return res;
        }
        return self->handleMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---- NativeMetadataWindow ----

NativeMetadataWindow::~NativeMetadataWindow() {
    close(false);
}

void NativeMetadataWindow::open(
        HWND ownerHwnd,
        HICON iconBig,
        HICON iconSmall,
        const Rect& monitorRect,
        const std::string& title,
        const std::string& text,
        std::function<void()> onClosed) {
    onClosed_ = std::move(onClosed);

    if (isOpen()) {
        update(title, text);
        SetForegroundWindow(hwnd());
        SetFocus(editHwnd_ != nullptr ? editHwnd_ : hwnd());
        return;
    }

    int winX = CW_USEDEFAULT;
    int winY = CW_USEDEFAULT;
    int winW = 1024;
    int winH = 768;
    if (hasSavedRect_) {
        winX = savedRect_.left;
        winY = savedRect_.top;
        winW = std::max(320, static_cast<int>(savedRect_.right - savedRect_.left));
        winH = std::max(240, static_cast<int>(savedRect_.bottom - savedRect_.top));
    } else {
        winW = std::min(winW, std::max(320, monitorRect.width - 40));
        winH = std::min(winH, std::max(240, monitorRect.height - 40));
        centerRectInBounds(monitorRect, winW, winH, winX, winY);
    }

    if (!createWindow(
                0,
                kWindowClass,
                L"Image Info",
                WS_OVERLAPPEDWINDOW,
                winX, winY, winW, winH,
                ownerHwnd,
                iconBig,
                iconSmall,
                reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1))) {
        return;
    }

    RECT client{};
    GetClientRect(hwnd(), &client);
    HINSTANCE instance = GetModuleHandleW(nullptr);
    editHwnd_ = CreateWindowExW(
            0, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
            0, 0, client.right - client.left, client.bottom - client.top,
            hwnd(), nullptr, instance, nullptr);

    if (editHwnd_ != nullptr) {
        if (!font_) {
            font_ = createDpiFont(10, L"Consolas", FIXED_PITCH | FF_MODERN);
        }
        if (font_) {
            SendMessageW(editHwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(font_.get()), TRUE);
        }
        SendMessageW(editHwnd_, EM_SETLIMITTEXT, 0, 0);
        SendMessageW(editHwnd_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(10, 10));
        editSubclassed_ = SetWindowSubclass(
                editHwnd_,
                &NativeMetadataWindow::editSubclassProc,
                kMetadataEditSubclassId,
                reinterpret_cast<DWORD_PTR>(this)) != FALSE;
    }

    update(title, text);
    ShowWindow(hwnd(), SW_SHOWNORMAL);
    UpdateWindow(hwnd());
    if (editHwnd_ != nullptr) {
        SetFocus(editHwnd_);
    }
}

void NativeMetadataWindow::update(const std::string& title, const std::string& text) {
    if (!isOpen() || editHwnd_ == nullptr) return;
    const std::wstring wTitle = utf8ToWide(title);
    const std::wstring wText = utf8ToWide(toPlatformLineEndings(text));
    SetWindowTextW(hwnd(), wTitle.c_str());
    SetWindowTextW(editHwnd_, wText.c_str());
    SendMessageW(editHwnd_, EM_SETSEL, 0, 0);
}

void NativeMetadataWindow::close(const bool invokeCloseCallback) {
    if (hwnd() == nullptr) return;
    if (IsWindow(hwnd()) && GetWindowRect(hwnd(), &savedRect_)) {
        hasSavedRect_ = true;
    }
    if (editHwnd_ != nullptr && editSubclassed_) {
        if (IsWindow(editHwnd_)) {
            RemoveWindowSubclass(editHwnd_, &NativeMetadataWindow::editSubclassProc, kMetadataEditSubclassId);
        }
        editSubclassed_ = false;
    }
    editHwnd_ = nullptr;
    destroyWindow();

    if (invokeCloseCallback && onClosed_) {
        auto cb = onClosed_;
        cb();
    }
}

void NativeMetadataWindow::onThemeChanged(bool) {
    if (hwnd() != nullptr) {
        InvalidateRect(hwnd(), nullptr, TRUE);
    }
    if (editHwnd_ != nullptr) {
        InvalidateRect(editHwnd_, nullptr, TRUE);
    }
}

LRESULT NativeMetadataWindow::handleMessage(const UINT msg, const WPARAM wParam, const LPARAM lParam) {
    if ((msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT) && isDarkMode()) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, RGB(255, 255, 255));
        SetBkColor(hdc, RGB(0, 0, 0));
        return reinterpret_cast<LRESULT>(GetStockObject(BLACK_BRUSH));
    }
    if (msg == WM_ERASEBKGND && isDarkMode()) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        RECT rc{};
        GetClientRect(hwnd(), &rc);
        FillRect(hdc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        return 1;
    }
    if (msg == WM_SIZE && editHwnd_ != nullptr) {
        RECT client{};
        GetClientRect(hwnd(), &client);
        MoveWindow(editHwnd_, 0, 0, client.right - client.left, client.bottom - client.top, TRUE);
        return 0;
    }
    if (msg == WM_SETFOCUS && editHwnd_ != nullptr) {
        SetFocus(editHwnd_);
        return 0;
    }
    if (msg == WM_KEYDOWN) {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if ((!ctrl && !alt && wParam == 'I') || wParam == VK_ESCAPE) {
            close(/*invokeCloseCallback=*/true);
            return 0;
        }
    }
    if (msg == WM_CLOSE) {
        close(/*invokeCloseCallback=*/true);
        return 0;
    }
    return Win32WindowBase::handleMessage(msg, wParam, lParam);
}

LRESULT CALLBACK NativeMetadataWindow::editSubclassProc(
        HWND hwnd, const UINT msg, const WPARAM wParam, const LPARAM lParam,
        const UINT_PTR subclassId, const DWORD_PTR refData) {
    auto* self = reinterpret_cast<NativeMetadataWindow*>(refData);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &NativeMetadataWindow::editSubclassProc, subclassId);
        if (self != nullptr) {
            self->editSubclassed_ = false;
            self->editHwnd_ = nullptr;
        }
        return DefSubclassProc(hwnd, msg, wParam, lParam);
    }
    if (msg == WM_CHAR && wParam == 1) {
        return 0;
    }
    if (msg == WM_KEYDOWN) {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if (ctrl && !alt && wParam == 'A') {
            SendMessageW(hwnd, EM_SETSEL, 0, -1);
            return 0;
        }
        if ((!ctrl && !alt && wParam == 'I') || wParam == VK_ESCAPE) {
            if (self != nullptr) {
                self->close(/*invokeCloseCallback=*/true);
            }
            return 0;
        }
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

// ---- NativeProgressDialog ----

NativeProgressDialog::~NativeProgressDialog() {
    close();
}

void NativeProgressDialog::open(
        HWND ownerHwnd,
        HICON iconBig,
        HICON iconSmall,
        const Rect& monitorRect,
        const std::string& title,
        const size_t totalSteps,
        std::atomic<bool>& cancelFlag) {
    close();
    cancelFlag_ = &cancelFlag;

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_PROGRESS_CLASS;
    InitCommonControlsEx(&icc);

    constexpr int DLG_W = 460;
    constexpr int DLG_H = 152;
    int dlgX = 0;
    int dlgY = 0;
    centerRectInBounds(monitorRect, DLG_W, DLG_H, dlgX, dlgY);
    const std::wstring wTitle = utf8ToWide(title.empty() ? "Working..." : title);

    if (!createWindow(
                WS_EX_DLGMODALFRAME,
                kWindowClass,
                wTitle.c_str(),
                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                dlgX, dlgY, DLG_W, DLG_H,
                ownerHwnd,
                iconBig,
                iconSmall,
                reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1))) {
        cancelFlag_ = nullptr;
        return;
    }

    if (!font_) {
        font_ = createDpiFont(9, L"Segoe UI", DEFAULT_PITCH | FF_SWISS);
    }

    RECT client{};
    GetClientRect(hwnd(), &client);
    const int cw = client.right - client.left;
    const int pad = 16;
    HINSTANCE instance = GetModuleHandleW(nullptr);

    labelHwnd_ = CreateWindowExW(
            0, L"STATIC", L"Preparing...",
            WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
            pad, 16, cw - pad * 2, 20,
            hwnd(), reinterpret_cast<HMENU>(static_cast<INT_PTR>(kProgressLabelId)),
            instance, nullptr);

    barHwnd_ = CreateWindowExW(
            0, PROGRESS_CLASSW, nullptr, WS_CHILD | WS_VISIBLE,
            pad, 44, cw - pad * 2, 22,
            hwnd(), reinterpret_cast<HMENU>(static_cast<INT_PTR>(kProgressBarId)),
            instance, nullptr);

    constexpr int BTN_W = 96;
    constexpr int BTN_H = 28;
    cancelBtnHwnd_ = CreateWindowExW(
            0, L"BUTTON", L"Cancel",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
            cw - pad - BTN_W, 78, BTN_W, BTN_H,
            hwnd(), reinterpret_cast<HMENU>(static_cast<INT_PTR>(kProgressCancelId)),
            instance, nullptr);

    if (font_) {
        if (labelHwnd_ != nullptr) {
            SendMessageW(labelHwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(font_.get()), TRUE);
        }
        if (cancelBtnHwnd_ != nullptr) {
            SendMessageW(cancelBtnHwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(font_.get()), TRUE);
        }
    }

    if (barHwnd_ != nullptr) {
        const int maxRange = static_cast<int>(std::max<size_t>(1, totalSteps) * 1000u);
        SendMessageW(barHwnd_, PBM_SETRANGE32, 0, static_cast<LPARAM>(maxRange));
        SendMessageW(barHwnd_, PBM_SETPOS, 0, 0);
    }

    ShowWindow(hwnd(), SW_SHOWNORMAL);
    UpdateWindow(hwnd());
    SetForegroundWindow(hwnd());
    if (cancelBtnHwnd_ != nullptr) {
        SetFocus(cancelBtnHwnd_);
    }
}

void NativeProgressDialog::update(const std::string& statusText, const int pos0ToTotalTimes1000) {
    if (!isOpen()) return;
    if (!statusText.empty() && labelHwnd_ != nullptr &&
        (cancelFlag_ == nullptr || !cancelFlag_->load(std::memory_order_relaxed))) {
        const std::wstring wStatus = utf8ToWide(statusText);
        SetWindowTextW(labelHwnd_, wStatus.c_str());
    }
    if (barHwnd_ != nullptr && pos0ToTotalTimes1000 >= 0) {
        SendMessageW(barHwnd_, PBM_SETPOS, static_cast<WPARAM>(pos0ToTotalTimes1000), 0);
    }
}

void NativeProgressDialog::bringToFront() {
    if (isOpen()) {
        SetWindowPos(hwnd(), HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void NativeProgressDialog::flashAttention() {
    if (isOpen()) {
        SetForegroundWindow(hwnd());
        FlashWindow(hwnd(), TRUE);
    }
}

void NativeProgressDialog::requestCancel() {
    if (cancelFlag_ != nullptr) {
        cancelFlag_->store(true, std::memory_order_relaxed);
    }
    if (cancelBtnHwnd_ != nullptr) {
        EnableWindow(cancelBtnHwnd_, FALSE);
        SetWindowTextW(cancelBtnHwnd_, L"Canceling...");
    }
    if (labelHwnd_ != nullptr) {
        SetWindowTextW(labelHwnd_, L"Canceling, finishing current item...");
    }
}

void NativeProgressDialog::close() {
    labelHwnd_ = nullptr;
    barHwnd_ = nullptr;
    cancelBtnHwnd_ = nullptr;
    cancelFlag_ = nullptr;
    destroyWindow();
}

bool NativeProgressDialog::isDialogMessage(MSG& msg) const {
    return isOpen() && IsDialogMessageW(hwnd(), &msg) != FALSE;
}

LRESULT NativeProgressDialog::handleMessage(const UINT msg, const WPARAM wParam, const LPARAM lParam) {
    if (msg == WM_COMMAND) {
        const WORD id = LOWORD(wParam);
        if (id == kProgressCancelId || id == IDCANCEL) {
            requestCancel();
            return 0;
        }
    }
    if ((msg == WM_KEYDOWN && wParam == VK_ESCAPE) || msg == WM_CLOSE) {
        requestCancel();
        return 0;
    }
    return Win32WindowBase::handleMessage(msg, wParam, lParam);
}

}  // namespace platform::win32_internal
