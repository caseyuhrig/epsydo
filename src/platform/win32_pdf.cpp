#include "platform/platform.hpp"
#include "platform/win32_internal.hpp"
#include "platform/win32_raii.hpp"

#include <windows.h>
#include <roapi.h>
#include <shcore.h>
#include <shlwapi.h>
#include <wincodec.h>
#include <winstring.h>
#include <wrl/client.h>
#include <windows.foundation.h>
#include <windows.storage.streams.h>
#include <windows.data.pdf.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <cwchar>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

#ifndef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000
#endif

namespace platform {

namespace {

// Lightweight WinRT async completion waiter (agile, ref-counted so caller timeouts/cancellations are safe).
struct WinRtAsyncWaitState {
    std::mutex mutex;
    std::condition_variable cv;
    bool completed = false;
    ABI::Windows::Foundation::AsyncStatus status = ABI::Windows::Foundation::AsyncStatus::Started;
};

template <typename HandlerInterface, typename AsyncPtr>
class WinRtCompletedHandler final : public HandlerInterface, public IAgileObject {
public:
    explicit WinRtCompletedHandler(std::shared_ptr<WinRtAsyncWaitState> state)
        : state_(std::move(state)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(HandlerInterface)) {
            *ppvObject = static_cast<HandlerInterface*>(this);
            AddRef();
            return S_OK;
        }
        if (riid == __uuidof(IAgileObject)) {
            *ppvObject = static_cast<IAgileObject*>(this);
            AddRef();
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return refCount_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG next = refCount_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (next == 0) delete this;
        return next;
    }

    HRESULT STDMETHODCALLTYPE Invoke(AsyncPtr*, ABI::Windows::Foundation::AsyncStatus status) override {
        {
            const std::lock_guard<std::mutex> lock(state_->mutex);
            state_->status = status;
            state_->completed = true;
        }
        state_->cv.notify_all();
        return S_OK;
    }

private:
    std::atomic<ULONG> refCount_{1};
    std::shared_ptr<WinRtAsyncWaitState> state_;
};

template <typename AsyncInterface>
bool waitForWinRtAsync(
        AsyncInterface* asyncObj,
        const std::shared_ptr<WinRtAsyncWaitState>& state,
        const std::chrono::steady_clock::time_point deadline,
        const std::function<bool()>& isCancelled) {
    std::unique_lock<std::mutex> lock(state->mutex);
    while (!state->completed) {
        if ((isCancelled && isCancelled()) || std::chrono::steady_clock::now() >= deadline) {
            lock.unlock();
            Microsoft::WRL::ComPtr<ABI::Windows::Foundation::IAsyncInfo> info;
            if (SUCCEEDED(asyncObj->QueryInterface(IID_PPV_ARGS(&info))) && info) {
                info->Cancel();
            }
            return false;
        }
        const auto remaining = deadline - std::chrono::steady_clock::now();
        const auto step = std::min(
                remaining,
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::milliseconds(50)));
        state->cv.wait_for(lock, step);
    }
    return state->status == ABI::Windows::Foundation::AsyncStatus::Completed;
}

struct WinRtPdfApi {
    using FnRoInitialize = HRESULT(WINAPI*)(RO_INIT_TYPE);
    using FnRoUninitialize = void(WINAPI*)();
    using FnRoGetActivationFactory = HRESULT(WINAPI*)(HSTRING, REFIID, void**);
    using FnRoActivateInstance = HRESULT(WINAPI*)(HSTRING, IInspectable**);
    using FnWindowsCreateString = HRESULT(WINAPI*)(PCNZWCH, UINT32, HSTRING*);
    using FnWindowsDeleteString = HRESULT(WINAPI*)(HSTRING);
    using FnCreateRasOverStream = HRESULT(WINAPI*)(IStream*, BSOS_OPTIONS, REFIID, void**);
    using FnCreateStreamOverRas = HRESULT(WINAPI*)(IUnknown*, REFIID, void**);

    FnRoInitialize roInitialize = nullptr;
    FnRoUninitialize roUninitialize = nullptr;
    FnRoGetActivationFactory roGetActivationFactory = nullptr;
    FnRoActivateInstance roActivateInstance = nullptr;
    FnWindowsCreateString windowsCreateString = nullptr;
    FnWindowsDeleteString windowsDeleteString = nullptr;
    FnCreateRasOverStream createRasOverStream = nullptr;
    FnCreateStreamOverRas createStreamOverRas = nullptr;
    bool available = false;

    static const WinRtPdfApi& get() {
        static WinRtPdfApi api = []() {
            WinRtPdfApi a;
            HMODULE combase = LoadLibraryW(L"combase.dll");
            HMODULE shcore = LoadLibraryW(L"shcore.dll");
            if (combase != nullptr && shcore != nullptr) {
                a.roInitialize = reinterpret_cast<FnRoInitialize>(GetProcAddress(combase, "RoInitialize"));
                a.roUninitialize = reinterpret_cast<FnRoUninitialize>(GetProcAddress(combase, "RoUninitialize"));
                a.roGetActivationFactory =
                        reinterpret_cast<FnRoGetActivationFactory>(GetProcAddress(combase, "RoGetActivationFactory"));
                a.roActivateInstance =
                        reinterpret_cast<FnRoActivateInstance>(GetProcAddress(combase, "RoActivateInstance"));
                a.windowsCreateString =
                        reinterpret_cast<FnWindowsCreateString>(GetProcAddress(combase, "WindowsCreateString"));
                a.windowsDeleteString =
                        reinterpret_cast<FnWindowsDeleteString>(GetProcAddress(combase, "WindowsDeleteString"));
                a.createRasOverStream = reinterpret_cast<FnCreateRasOverStream>(
                        GetProcAddress(shcore, "CreateRandomAccessStreamOverStream"));
                a.createStreamOverRas = reinterpret_cast<FnCreateStreamOverRas>(
                        GetProcAddress(shcore, "CreateStreamOverRandomAccessStream"));
                a.available = a.roInitialize && a.roUninitialize && a.roGetActivationFactory &&
                              a.roActivateInstance && a.windowsCreateString && a.windowsDeleteString &&
                              a.createRasOverStream && a.createStreamOverRas;
            }
            return a;
        }();
        return api;
    }
};

class ScopedHString {
public:
    ScopedHString(const WinRtPdfApi& api, const wchar_t* str) : api_(api) {
        if (str != nullptr && api_.windowsCreateString != nullptr) {
            api_.windowsCreateString(str, static_cast<UINT32>(std::wcslen(str)), &hstr_);
        }
    }
    ~ScopedHString() {
        if (hstr_ != nullptr && api_.windowsDeleteString != nullptr) {
            api_.windowsDeleteString(hstr_);
        }
    }
    ScopedHString(const ScopedHString&) = delete;
    ScopedHString& operator=(const ScopedHString&) = delete;
    HSTRING get() const { return hstr_; }

private:
    const WinRtPdfApi& api_;
    HSTRING hstr_ = nullptr;
};

}  // namespace

RgbaBitmap renderPdfFirstPageRgba(
        const std::filesystem::path& pdfPath,
        const int maxDim,
        const int timeoutMs,
        const std::function<bool()>& isCancelled) {
    RgbaBitmap out;
    try {
        if (pdfPath.empty() || maxDim <= 0) return out;
        if (isCancelled && isCancelled()) return out;

        const WinRtPdfApi& api = WinRtPdfApi::get();
        if (!api.available) return out;

        const std::filesystem::path full = win32_internal::fastFullPath(pdfPath);
        if (full.empty()) return out;

        const DWORD attrs = GetFileAttributesW(full.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            return out;
        }
        if ((attrs & FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS) != 0) {
            return out;
        }

        const HRESULT roHr = api.roInitialize(RO_INIT_MULTITHREADED);
        const bool shouldUninit = (roHr == S_OK || roHr == S_FALSE);
        struct RoGuard {
            const WinRtPdfApi& apiRef;
            bool uninit = false;
            ~RoGuard() {
                if (uninit) apiRef.roUninitialize();
            }
        } roGuard{api, shouldUninit};

        if (FAILED(roHr) && roHr != RPC_E_CHANGED_MODE) {
            return out;
        }

        const auto deadline = std::chrono::steady_clock::now() +
                std::chrono::milliseconds(std::clamp(timeoutMs, 1000, 60000));

        Microsoft::WRL::ComPtr<IStream> fileStream;
        if (FAILED(SHCreateStreamOnFileEx(
                full.c_str(),
                STGM_READ | STGM_SHARE_DENY_NONE,
                FILE_ATTRIBUTE_NORMAL,
                FALSE,
                nullptr,
                &fileStream)) ||
            !fileStream) {
            return out;
        }

        Microsoft::WRL::ComPtr<ABI::Windows::Storage::Streams::IRandomAccessStream> inputRas;
        if (FAILED(api.createRasOverStream(
                fileStream.Get(), BSOS_DEFAULT, IID_PPV_ARGS(&inputRas))) ||
            !inputRas) {
            return out;
        }
        win32_internal::ScopedClosable inputRasGuard(inputRas.Get());

        ScopedHString pdfDocClass(api, RuntimeClass_Windows_Data_Pdf_PdfDocument);
        Microsoft::WRL::ComPtr<ABI::Windows::Data::Pdf::IPdfDocumentStatics> pdfStatics;
        if (FAILED(api.roGetActivationFactory(pdfDocClass.get(), IID_PPV_ARGS(&pdfStatics))) || !pdfStatics) {
            return out;
        }

        using LoadOp = ABI::Windows::Foundation::IAsyncOperation<ABI::Windows::Data::Pdf::PdfDocument*>;
        using LoadHandler = WinRtCompletedHandler<
                ABI::Windows::Foundation::IAsyncOperationCompletedHandler<ABI::Windows::Data::Pdf::PdfDocument*>,
                LoadOp>;

        Microsoft::WRL::ComPtr<LoadOp> loadOp;
        if (FAILED(pdfStatics->LoadFromStreamAsync(inputRas.Get(), &loadOp)) || !loadOp) {
            return out;
        }

        auto loadState = std::make_shared<WinRtAsyncWaitState>();
        Microsoft::WRL::ComPtr<LoadHandler> loadHandler;
        loadHandler.Attach(new LoadHandler(loadState));
        if (FAILED(loadOp->put_Completed(loadHandler.Get()))) {
            return out;
        }
        if (!waitForWinRtAsync(loadOp.Get(), loadState, deadline, isCancelled)) {
            return out;
        }

        Microsoft::WRL::ComPtr<ABI::Windows::Data::Pdf::IPdfDocument> pdfDoc;
        if (FAILED(loadOp->GetResults(&pdfDoc)) || !pdfDoc) {
            return out;
        }

        UINT32 pageCount = 0;
        if (FAILED(pdfDoc->get_PageCount(&pageCount)) || pageCount == 0) {
            return out;
        }

        Microsoft::WRL::ComPtr<ABI::Windows::Data::Pdf::IPdfPage> page;
        if (FAILED(pdfDoc->GetPage(0, &page)) || !page) {
            return out;
        }
        win32_internal::ScopedClosable pageGuard(page.Get());

        ABI::Windows::Foundation::Size pageSize{};
        if (FAILED(page->get_Size(&pageSize)) || pageSize.Width <= 0.0f || pageSize.Height <= 0.0f) {
            return out;
        }

        const double scale = std::min(
                static_cast<double>(maxDim) / static_cast<double>(pageSize.Width),
                static_cast<double>(maxDim) / static_cast<double>(pageSize.Height));
        const int dstW = std::clamp(static_cast<int>(std::lround(pageSize.Width * scale)), 1, maxDim);
        const int dstH = std::clamp(static_cast<int>(std::lround(pageSize.Height * scale)), 1, maxDim);

        ScopedHString optionsClass(api, RuntimeClass_Windows_Data_Pdf_PdfPageRenderOptions);
        Microsoft::WRL::ComPtr<IInspectable> optionsInsp;
        Microsoft::WRL::ComPtr<ABI::Windows::Data::Pdf::IPdfPageRenderOptions> options;
        if (FAILED(api.roActivateInstance(optionsClass.get(), &optionsInsp)) ||
            !optionsInsp ||
            FAILED(optionsInsp.As(&options)) ||
            !options) {
            return out;
        }

        options->put_DestinationWidth(static_cast<UINT32>(dstW));
        options->put_DestinationHeight(static_cast<UINT32>(dstH));
        ABI::Windows::UI::Color white{255, 255, 255, 255};
        options->put_BackgroundColor(white);

        ScopedHString memStreamClass(api, RuntimeClass_Windows_Storage_Streams_InMemoryRandomAccessStream);
        Microsoft::WRL::ComPtr<IInspectable> memInsp;
        Microsoft::WRL::ComPtr<ABI::Windows::Storage::Streams::IRandomAccessStream> outRas;
        if (FAILED(api.roActivateInstance(memStreamClass.get(), &memInsp)) ||
            !memInsp ||
            FAILED(memInsp.As(&outRas)) ||
            !outRas) {
            return out;
        }
        win32_internal::ScopedClosable outRasGuard(outRas.Get());

        using RenderAction = ABI::Windows::Foundation::IAsyncAction;
        using RenderHandler = WinRtCompletedHandler<
                ABI::Windows::Foundation::IAsyncActionCompletedHandler,
                RenderAction>;

        Microsoft::WRL::ComPtr<RenderAction> renderAction;
        if (FAILED(page->RenderWithOptionsToStreamAsync(outRas.Get(), options.Get(), &renderAction)) ||
            !renderAction) {
            return out;
        }

        auto renderState = std::make_shared<WinRtAsyncWaitState>();
        Microsoft::WRL::ComPtr<RenderHandler> renderHandler;
        renderHandler.Attach(new RenderHandler(renderState));
        if (FAILED(renderAction->put_Completed(renderHandler.Get())) ||
            !waitForWinRtAsync(renderAction.Get(), renderState, deadline, isCancelled)) {
            return out;
        }

        Microsoft::WRL::ComPtr<IStream> outStream;
        if (SUCCEEDED(api.createStreamOverRas(outRas.Get(), IID_PPV_ARGS(&outStream))) && outStream) {
            LARGE_INTEGER zero{};
            if (SUCCEEDED(outStream->Seek(zero, STREAM_SEEK_SET, nullptr))) {
                Microsoft::WRL::ComPtr<IWICImagingFactory> wicFactory;
                if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                        IID_PPV_ARGS(&wicFactory))) && wicFactory) {
                    Microsoft::WRL::ComPtr<IWICBitmapDecoder> decoder;
                    if (SUCCEEDED(wicFactory->CreateDecoderFromStream(
                            outStream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) && decoder) {
                        Microsoft::WRL::ComPtr<IWICBitmapFrameDecode> frame;
                        if (SUCCEEDED(decoder->GetFrame(0, &frame)) && frame) {
                            UINT w = 0, h = 0;
                            if (SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0 && w <= 8192 && h <= 8192) {
                                Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
                                if (SUCCEEDED(wicFactory->CreateFormatConverter(&converter)) && converter &&
                                    SUCCEEDED(converter->Initialize(
                                            frame.Get(), GUID_WICPixelFormat32bppRGBA,
                                            WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                                    const UINT stride = w * 4u;
                                    const size_t totalBytes = static_cast<size_t>(stride) * static_cast<size_t>(h);
                                    std::vector<uint8_t> rgba(totalBytes);
                                    if (SUCCEEDED(converter->CopyPixels(
                                            nullptr, stride, static_cast<UINT>(totalBytes), rgba.data()))) {
                                        out.width = static_cast<int>(w);
                                        out.height = static_cast<int>(h);
                                        out.rgba = std::move(rgba);
                                        out.isThumbnail = true;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        return out;
    } catch (...) {
        return {};
    }
}

}  // namespace platform
