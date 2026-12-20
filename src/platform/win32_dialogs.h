#pragma once

#include "../platform.h"
#include "win32_internal.h"
#include "win32_raii.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <string>

namespace platform::win32_internal {

// Base class for native Win32 auxiliary windows (metadata viewer, progress dialog).
// Provides shared window-class registration, WM_NCCREATE GWLP_USERDATA dispatch,
// app icon assignment, DPI GUI font creation, and immersive dark title bar support.
class Win32WindowBase {
public:
    Win32WindowBase() = default;
    virtual ~Win32WindowBase();

    Win32WindowBase(const Win32WindowBase&) = delete;
    Win32WindowBase& operator=(const Win32WindowBase&) = delete;
    Win32WindowBase(Win32WindowBase&&) = delete;
    Win32WindowBase& operator=(Win32WindowBase&&) = delete;

    HWND hwnd() const noexcept { return hwnd_; }
    bool isOpen() const noexcept { return hwnd_ != nullptr && IsWindow(hwnd_) != FALSE; }
    bool isDarkMode() const noexcept { return darkMode_; }

    static bool ensureWindowClassRegistered(
            const wchar_t* className,
            HICON iconBig,
            HICON iconSmall,
            HBRUSH backgroundBrush);
    static void unregisterWindowClass(const wchar_t* className);

protected:
    bool createWindow(
            DWORD exStyle,
            const wchar_t* className,
            const wchar_t* title,
            DWORD style,
            int x,
            int y,
            int width,
            int height,
            HWND ownerHwnd,
            HICON iconBig,
            HICON iconSmall,
            HBRUSH backgroundBrush);
    void destroyWindow();
    UniqueFont createDpiFont(
            int pointSize,
            const wchar_t* faceName,
            DWORD pitchAndFamily,
            int weight = FW_NORMAL) const;

    virtual LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    virtual void onThemeChanged(bool darkMode);

private:
    static LRESULT CALLBACK staticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    HWND hwnd_ = nullptr;
    bool darkMode_ = false;
};

// Modeless read-only metadata inspector window with monospace DPI font and dark mode support.
class NativeMetadataWindow final : public Win32WindowBase {
public:
    static constexpr const wchar_t* kWindowClass = L"epsydo_metadata_window";

    NativeMetadataWindow() = default;
    ~NativeMetadataWindow() override;

    void open(
            HWND ownerHwnd,
            HICON iconBig,
            HICON iconSmall,
            const Rect& monitorRect,
            const std::string& title,
            const std::string& text,
            std::function<void()> onClosed);
    void update(const std::string& title, const std::string& text);
    void close(bool invokeCloseCallback = false);

protected:
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) override;
    void onThemeChanged(bool darkMode) override;

private:
    static LRESULT CALLBACK editSubclassProc(
            HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
            UINT_PTR subclassId, DWORD_PTR refData);

    HWND editHwnd_ = nullptr;
    bool editSubclassed_ = false;
    UniqueFont font_;
    RECT savedRect_{};
    bool hasSavedRect_ = false;
    std::function<void()> onClosed_;
};

// Modeless file-operation progress dialog with progress bar, cancel button, and dark title bar support.
class NativeProgressDialog final : public Win32WindowBase {
public:
    static constexpr const wchar_t* kWindowClass = L"epsydo_move_progress_window";

    NativeProgressDialog() = default;
    ~NativeProgressDialog() override;

    void open(
            HWND ownerHwnd,
            HICON iconBig,
            HICON iconSmall,
            const Rect& monitorRect,
            const std::string& title,
            size_t totalSteps,
            std::atomic<bool>& cancelFlag);
    void update(const std::string& statusText, int pos0ToTotalTimes1000);
    void bringToFront();
    void flashAttention();
    void requestCancel();
    void close();
    bool isDialogMessage(MSG& msg) const;

protected:
    LRESULT handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) override;

private:
    HWND labelHwnd_ = nullptr;
    HWND barHwnd_ = nullptr;
    HWND cancelBtnHwnd_ = nullptr;
    UniqueFont font_;
    std::atomic<bool>* cancelFlag_ = nullptr;
};

}  // namespace platform::win32_internal
