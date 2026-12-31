#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <wrl/client.h>
#include <windows.foundation.h>

#include <type_traits>
#include <utility>

namespace platform::win32_internal {

// Non-copyable, movable RAII wrapper for Win32 kernel HANDLEs.
// Treats both nullptr and INVALID_HANDLE_VALUE as empty/invalid.
class UniqueHandle {
public:
    UniqueHandle() = default;
    explicit UniqueHandle(HANDLE handle) noexcept
        : handle_(isValid(handle) ? handle : nullptr) {}

    ~UniqueHandle() { reset(); }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept
        : handle_(std::exchange(other.handle_, nullptr)) {}

    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    static bool isValid(HANDLE h) noexcept {
        return h != nullptr && h != INVALID_HANDLE_VALUE;
    }

    void reset(HANDLE handle = nullptr) noexcept {
        if (isValid(handle_)) {
            CloseHandle(handle_);
        }
        handle_ = isValid(handle) ? handle : nullptr;
    }

    HANDLE release() noexcept {
        return std::exchange(handle_, nullptr);
    }

    HANDLE get() const noexcept { return handle_; }
    HANDLE* put() noexcept {
        reset();
        return &handle_;
    }

    explicit operator bool() const noexcept { return isValid(handle_); }

private:
    HANDLE handle_ = nullptr;
};

// Non-copyable, movable RAII wrapper for GDI objects deleted via DeleteObject
// (HBITMAP, HFONT, HBRUSH, HRGN, HPEN, etc.).
template <typename T>
class UniqueGdiObj {
public:
    UniqueGdiObj() = default;
    explicit UniqueGdiObj(T handle) noexcept : handle_(handle) {}

    ~UniqueGdiObj() { reset(); }

    UniqueGdiObj(const UniqueGdiObj&) = delete;
    UniqueGdiObj& operator=(const UniqueGdiObj&) = delete;

    UniqueGdiObj(UniqueGdiObj&& other) noexcept
        : handle_(std::exchange(other.handle_, nullptr)) {}

    UniqueGdiObj& operator=(UniqueGdiObj&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    void reset(T handle = nullptr) noexcept {
        if (handle_ != nullptr) {
            DeleteObject(handle_);
        }
        handle_ = handle;
    }

    T release() noexcept {
        return std::exchange(handle_, nullptr);
    }

    T get() const noexcept { return handle_; }
    T* put() noexcept {
        reset();
        return &handle_;
    }

    explicit operator bool() const noexcept { return handle_ != nullptr; }

private:
    T handle_ = nullptr;
};

using UniqueBitmap = UniqueGdiObj<HBITMAP>;
using UniqueFont = UniqueGdiObj<HFONT>;
using UniqueBrush = UniqueGdiObj<HBRUSH>;
using UniqueRgn = UniqueGdiObj<HRGN>;

// Non-copyable, movable RAII wrapper for HICON (DestroyIcon).
class UniqueIcon {
public:
    UniqueIcon() = default;
    explicit UniqueIcon(HICON icon) noexcept : icon_(icon) {}

    ~UniqueIcon() { reset(); }

    UniqueIcon(const UniqueIcon&) = delete;
    UniqueIcon& operator=(const UniqueIcon&) = delete;

    UniqueIcon(UniqueIcon&& other) noexcept
        : icon_(std::exchange(other.icon_, nullptr)) {}

    UniqueIcon& operator=(UniqueIcon&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    void reset(HICON icon = nullptr) noexcept {
        if (icon_ != nullptr) {
            DestroyIcon(icon_);
        }
        icon_ = icon;
    }

    HICON release() noexcept {
        return std::exchange(icon_, nullptr);
    }

    HICON get() const noexcept { return icon_; }
    HICON* put() noexcept {
        reset();
        return &icon_;
    }

    explicit operator bool() const noexcept { return icon_ != nullptr; }

private:
    HICON icon_ = nullptr;
};

// Non-copyable, movable RAII wrapper for HDC acquired via GetDC(hwnd) and released via ReleaseDC(hwnd, hdc).
class UniqueWindowDc {
public:
    UniqueWindowDc() = default;
    UniqueWindowDc(HWND hwnd, HDC hdc) noexcept : hwnd_(hwnd), hdc_(hdc) {}

    static UniqueWindowDc fromWindow(HWND hwnd) noexcept {
        return UniqueWindowDc(hwnd, GetDC(hwnd));
    }

    static UniqueWindowDc screen() noexcept {
        return UniqueWindowDc(nullptr, GetDC(nullptr));
    }

    ~UniqueWindowDc() { reset(); }

    UniqueWindowDc(const UniqueWindowDc&) = delete;
    UniqueWindowDc& operator=(const UniqueWindowDc&) = delete;

    UniqueWindowDc(UniqueWindowDc&& other) noexcept
        : hwnd_(std::exchange(other.hwnd_, nullptr)),
          hdc_(std::exchange(other.hdc_, nullptr)) {}

    UniqueWindowDc& operator=(UniqueWindowDc&& other) noexcept {
        if (this != &other) {
            reset();
            hwnd_ = std::exchange(other.hwnd_, nullptr);
            hdc_ = std::exchange(other.hdc_, nullptr);
        }
        return *this;
    }

    void reset(HWND hwnd = nullptr, HDC hdc = nullptr) noexcept {
        if (hdc_ != nullptr) {
            ReleaseDC(hwnd_, hdc_);
        }
        hwnd_ = hwnd;
        hdc_ = hdc;
    }

    HDC get() const noexcept { return hdc_; }
    explicit operator bool() const noexcept { return hdc_ != nullptr; }

private:
    HWND hwnd_ = nullptr;
    HDC hdc_ = nullptr;
};

// Non-copyable, movable RAII wrapper for memory DC created via CreateCompatibleDC (DeleteDC).
class UniqueCompatibleDc {
public:
    UniqueCompatibleDc() = default;
    explicit UniqueCompatibleDc(HDC hdc) noexcept : hdc_(hdc) {}

    ~UniqueCompatibleDc() { reset(); }

    UniqueCompatibleDc(const UniqueCompatibleDc&) = delete;
    UniqueCompatibleDc& operator=(const UniqueCompatibleDc&) = delete;

    UniqueCompatibleDc(UniqueCompatibleDc&& other) noexcept
        : hdc_(std::exchange(other.hdc_, nullptr)) {}

    UniqueCompatibleDc& operator=(UniqueCompatibleDc&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    void reset(HDC hdc = nullptr) noexcept {
        if (hdc_ != nullptr) {
            DeleteDC(hdc_);
        }
        hdc_ = hdc;
    }

    HDC release() noexcept {
        return std::exchange(hdc_, nullptr);
    }

    HDC get() const noexcept { return hdc_; }
    explicit operator bool() const noexcept { return hdc_ != nullptr; }

private:
    HDC hdc_ = nullptr;
};

// Non-copyable, movable RAII wrapper for HMENU (DestroyMenu).
class UniqueMenu {
public:
    UniqueMenu() = default;
    explicit UniqueMenu(HMENU menu) noexcept : menu_(menu) {}

    ~UniqueMenu() { reset(); }

    UniqueMenu(const UniqueMenu&) = delete;
    UniqueMenu& operator=(const UniqueMenu&) = delete;

    UniqueMenu(UniqueMenu&& other) noexcept
        : menu_(std::exchange(other.menu_, nullptr)) {}

    UniqueMenu& operator=(UniqueMenu&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    void reset(HMENU menu = nullptr) noexcept {
        if (menu_ != nullptr) {
            DestroyMenu(menu_);
        }
        menu_ = menu;
    }

    HMENU release() noexcept {
        return std::exchange(menu_, nullptr);
    }

    HMENU get() const noexcept { return menu_; }
    explicit operator bool() const noexcept { return menu_ != nullptr; }

private:
    HMENU menu_ = nullptr;
};

// Non-copyable, movable RAII wrapper for registry HKEY handles (RegCloseKey).
class UniqueRegKey {
public:
    UniqueRegKey() = default;
    explicit UniqueRegKey(HKEY h) noexcept : h_(h) {}

    ~UniqueRegKey() { reset(); }

    UniqueRegKey(const UniqueRegKey&) = delete;
    UniqueRegKey& operator=(const UniqueRegKey&) = delete;

    UniqueRegKey(UniqueRegKey&& other) noexcept
        : h_(std::exchange(other.h_, nullptr)) {}

    UniqueRegKey& operator=(UniqueRegKey&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    void reset(HKEY h = nullptr) noexcept {
        if (h_ != nullptr) {
            RegCloseKey(h_);
        }
        h_ = h;
    }

    HKEY release() noexcept {
        return std::exchange(h_, nullptr);
    }

    HKEY get() const noexcept { return h_; }
    HKEY* put() noexcept {
        reset();
        return &h_;
    }

    explicit operator bool() const noexcept { return h_ != nullptr; }

private:
    HKEY h_ = nullptr;
};

// Non-copyable, movable RAII wrapper for CoTaskMemAlloc/Shell-allocated pointers freed via CoTaskMemFree
// (e.g., PWSTR, PIDLIST_ABSOLUTE, PITEMID_CHILD).
template <typename T>
class UniqueCoTaskMem {
    static_assert(std::is_pointer_v<T>, "UniqueCoTaskMem<T> requires a pointer type (e.g. PWSTR, PIDLIST_ABSOLUTE)");

public:
    UniqueCoTaskMem() = default;
    explicit UniqueCoTaskMem(T ptr) noexcept : ptr_(ptr) {}

    ~UniqueCoTaskMem() { reset(); }

    UniqueCoTaskMem(const UniqueCoTaskMem&) = delete;
    UniqueCoTaskMem& operator=(const UniqueCoTaskMem&) = delete;

    UniqueCoTaskMem(UniqueCoTaskMem&& other) noexcept
        : ptr_(std::exchange(other.ptr_, nullptr)) {}

    UniqueCoTaskMem& operator=(UniqueCoTaskMem&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    void reset(T ptr = nullptr) noexcept {
        if (ptr_ != nullptr) {
            CoTaskMemFree(ptr_);
        }
        ptr_ = ptr;
    }

    T release() noexcept {
        return std::exchange(ptr_, nullptr);
    }

    T get() const noexcept { return ptr_; }
    T* put() noexcept {
        reset();
        return &ptr_;
    }

    explicit operator bool() const noexcept { return ptr_ != nullptr; }

private:
    T ptr_ = nullptr;
};

// Non-copyable, movable RAII wrapper for shell PIDLs freed via ILFree
// (e.g., returned by ILCreateFromPathW).
class UniquePidl {
public:
    UniquePidl() = default;
    explicit UniquePidl(PIDLIST_ABSOLUTE pidl) noexcept : pidl_(pidl) {}

    ~UniquePidl() { reset(); }

    UniquePidl(const UniquePidl&) = delete;
    UniquePidl& operator=(const UniquePidl&) = delete;

    UniquePidl(UniquePidl&& other) noexcept
        : pidl_(std::exchange(other.pidl_, nullptr)) {}

    UniquePidl& operator=(UniquePidl&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    void reset(PIDLIST_ABSOLUTE pidl = nullptr) noexcept {
        if (pidl_ != nullptr) {
            ILFree(pidl_);
        }
        pidl_ = pidl;
    }

    PIDLIST_ABSOLUTE release() noexcept {
        return std::exchange(pidl_, nullptr);
    }

    PIDLIST_ABSOLUTE get() const noexcept { return pidl_; }
    PIDLIST_ABSOLUTE* put() noexcept {
        reset();
        return &pidl_;
    }

    explicit operator bool() const noexcept { return pidl_ != nullptr; }

private:
    PIDLIST_ABSOLUTE pidl_ = nullptr;
};

// Thread-scoped COM STA initializer. Calls CoUninitialize only if CoInitializeEx succeeded.
class ScopedComSta {
public:
    ScopedComSta() noexcept {
        hr_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        uninit_ = SUCCEEDED(hr_);
    }

    ~ScopedComSta() {
        if (uninit_) {
            CoUninitialize();
        }
    }

    ScopedComSta(const ScopedComSta&) = delete;
    ScopedComSta& operator=(const ScopedComSta&) = delete;
    ScopedComSta(ScopedComSta&&) = delete;
    ScopedComSta& operator=(ScopedComSta&&) = delete;

    HRESULT hr() const noexcept { return hr_; }
    bool ok() const noexcept { return SUCCEEDED(hr_) || hr_ == RPC_E_CHANGED_MODE; }

private:
    HRESULT hr_ = E_FAIL;
    bool uninit_ = false;
};

// Non-copyable, movable WinRT IClosable::Close() guard.
// Accepts any WinRT ABI COM interface pointer (queries ABI::Windows::Foundation::IClosable on close).
template <typename T = IUnknown>
class ScopedClosable {
public:
    ScopedClosable() = default;
    explicit ScopedClosable(T* obj) noexcept : obj_(obj) {}

    ~ScopedClosable() { close(); }

    ScopedClosable(const ScopedClosable&) = delete;
    ScopedClosable& operator=(const ScopedClosable&) = delete;

    ScopedClosable(ScopedClosable&& other) noexcept
        : obj_(std::exchange(other.obj_, nullptr)) {}

    ScopedClosable& operator=(ScopedClosable&& other) noexcept {
        if (this != &other) {
            close();
            obj_ = std::exchange(other.obj_, nullptr);
        }
        return *this;
    }

    void close() noexcept {
        T* p = std::exchange(obj_, nullptr);
        if (p == nullptr) return;
        if constexpr (std::is_same_v<T, ABI::Windows::Foundation::IClosable>) {
            p->Close();
        } else {
            Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IClosable> closable;
            if (SUCCEEDED(p->QueryInterface(IID_PPV_ARGS(&closable))) && closable) {
                closable->Close();
            }
        }
    }

    T* get() const noexcept { return obj_; }
    T* release() noexcept { return std::exchange(obj_, nullptr); }
    explicit operator bool() const noexcept { return obj_ != nullptr; }

private:
    T* obj_ = nullptr;
};

}  // namespace platform::win32_internal
