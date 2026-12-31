#include "platform/platform.hpp"

#include "platform/win32_internal.hpp"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace platform {
namespace {

struct WinHttpHandle {
    HINTERNET h = nullptr;
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET handle) noexcept : h(handle) {}
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    ~WinHttpHandle() {
        reset();
    }
    void reset(HINTERNET handle = nullptr) noexcept {
        if (h != nullptr) {
            WinHttpCloseHandle(h);
        }
        h = handle;
    }
    explicit operator bool() const noexcept { return h != nullptr; }
};

constexpr size_t kMaxHttpResponseBytes = 16ull * 1024ull * 1024ull;

}  // namespace

HttpResponse httpGet(
        const std::string& url,
        const int timeoutMs,
        const std::vector<std::pair<std::string, std::string>>& headers,
        const std::function<bool()>& isCancelled) {
    HttpResponse res;
    if (url.empty() || (isCancelled && isCancelled())) return res;

    const std::wstring wUrl = win32_internal::utf8ToWide(url);
    if (wUrl.empty()) return res;

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    uc.dwSchemeLength = static_cast<DWORD>(-1);
    uc.dwHostNameLength = static_cast<DWORD>(-1);
    uc.dwUrlPathLength = static_cast<DWORD>(-1);
    uc.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(wUrl.c_str(), static_cast<DWORD>(wUrl.size()), 0, &uc)) {
        return res;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) {
        return res;
    }

    const std::wstring host(uc.lpszHostName, uc.dwHostNameLength);
    std::wstring pathAndQuery;
    if (uc.lpszUrlPath != nullptr && uc.dwUrlPathLength > 0) {
        pathAndQuery.assign(uc.lpszUrlPath, uc.dwUrlPathLength);
    } else {
        pathAndQuery = L"/";
    }
    if (uc.lpszExtraInfo != nullptr && uc.dwExtraInfoLength > 0) {
        pathAndQuery.append(uc.lpszExtraInfo, uc.dwExtraInfoLength);
    }

    WinHttpHandle session(WinHttpOpen(
            L"epsydo/1.0 (+https://github.com/caseyuhrig/epsydo)",
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0));
    if (!session) {
        session.reset(WinHttpOpen(
                L"epsydo/1.0 (+https://github.com/caseyuhrig/epsydo)",
                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS,
                0));
    }
    if (!session) return res;

    const int clampedTimeout = std::clamp(timeoutMs, 1000, 30000);
    WinHttpSetTimeouts(session.h, clampedTimeout, clampedTimeout, clampedTimeout, clampedTimeout);

    if (isCancelled && isCancelled()) return res;

    WinHttpHandle connect(WinHttpConnect(session.h, host.c_str(), uc.nPort, 0));
    if (!connect) return res;

    const DWORD reqFlags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    WinHttpHandle request(WinHttpOpenRequest(
            connect.h,
            L"GET",
            pathAndQuery.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            reqFlags));
    if (!request) return res;

    std::wstring headerBlock;
    for (const auto& [k, v] : headers) {
        if (k.empty()) continue;
        headerBlock += win32_internal::utf8ToWide(k);
        headerBlock += L": ";
        headerBlock += win32_internal::utf8ToWide(v);
        headerBlock += L"\r\n";
    }

    if (isCancelled && isCancelled()) return res;

    const BOOL sent = WinHttpSendRequest(
            request.h,
            headerBlock.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headerBlock.c_str(),
            headerBlock.empty() ? 0 : static_cast<DWORD>(headerBlock.size()),
            WINHTTP_NO_REQUEST_DATA,
            0,
            0,
            0);
    if (!sent) return res;
    if (isCancelled && isCancelled()) return res;

    if (!WinHttpReceiveResponse(request.h, nullptr)) {
        return res;
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    if (!WinHttpQueryHeaders(
                request.h,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &statusCode,
                &statusSize,
                WINHTTP_NO_HEADER_INDEX)) {
        return res;
    }
    res.statusCode = static_cast<int>(statusCode);

    std::vector<uint8_t> body;
    for (;;) {
        if (isCancelled && isCancelled()) {
            res.statusCode = 0;
            res.body.clear();
            return res;
        }
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(request.h, &avail)) {
            res.statusCode = 0;
            res.body.clear();
            return res;
        }
        if (avail == 0) break;
        const size_t chunk = std::min<size_t>(avail, 65536u);
        if (body.size() + chunk > kMaxHttpResponseBytes) {
            res.statusCode = 0;
            res.body.clear();
            return res;
        }
        const size_t oldSize = body.size();
        body.resize(oldSize + chunk);
        DWORD bytesRead = 0;
        if (!WinHttpReadData(request.h, body.data() + oldSize, static_cast<DWORD>(chunk), &bytesRead)) {
            res.statusCode = 0;
            res.body.clear();
            return res;
        }
        body.resize(oldSize + bytesRead);
        if (bytesRead == 0) break;
    }

    res.body = std::move(body);
    return res;
}

}  // namespace platform
