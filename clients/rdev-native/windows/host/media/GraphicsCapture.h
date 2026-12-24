#pragma once

#include "Desktop.h"
#include <objidl.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.foundation.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <type_traits>

extern "C" {
struct TvSehCallResult {
    HRESULT hr;
    DWORD exceptionCode;
    int caught;
};
TvSehCallResult tv_seh_call_hr(HRESULT (*fn)(void*), void* ctx);
}

namespace tv {
struct SehCallResult {
    HRESULT hr = S_OK;
    DWORD exceptionCode = 0;
    bool caught = false;
};

inline SehCallResult sehCallHr(HRESULT (*fn)(void*), void* ctx) noexcept {
    const TvSehCallResult raw = tv_seh_call_hr(fn, ctx);
    return {raw.hr, raw.exceptionCode, raw.caught != 0};
}

template <class Fn>
inline SehCallResult sehInvokeHr(Fn&& fn) noexcept {
    auto thunk = [](void* raw) -> HRESULT {
        return (*static_cast<std::remove_reference_t<Fn>*>(raw))();
    };
    return sehCallHr(thunk, &fn);
}

inline void sehRelease(IUnknown* raw) noexcept {
    if (!raw) return;
    sehInvokeHr([&] {
        raw->Release();
        return S_OK;
    });
}

inline void sehCloseClosable(IUnknown* obj) noexcept {
    if (!obj) return;
    ABI::Windows::Foundation::IClosable* rawClosable = nullptr;
    const SehCallResult qi = sehInvokeHr([&] {
        return obj->QueryInterface(__uuidof(ABI::Windows::Foundation::IClosable),
                                   reinterpret_cast<void**>(&rawClosable));
    });
    if (!qi.caught && SUCCEEDED(qi.hr) && rawClosable) {
        sehInvokeHr([&] { return rawClosable->Close(); });
    }
    sehRelease(rawClosable);
}

template <typename T>
class SehComPtr {
    T* ptr_ = nullptr;
public:
    SehComPtr() = default;
    ~SehComPtr() { reset(); }
    SehComPtr(const SehComPtr&) = delete;
    SehComPtr& operator=(const SehComPtr&) = delete;
    void attach(T* raw) noexcept {
        reset();
        ptr_ = raw;
    }
    void reset() noexcept {
        T* raw = ptr_;
        ptr_ = nullptr;
        sehRelease(raw);
    }
    T* get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }
};

template <typename T>
inline SehCallResult sehQueryInterface(IUnknown* src, SehComPtr<T>& out) noexcept {
    out.reset();
    if (!src) return {E_POINTER, 0, false};
    T* raw = nullptr;
    const SehCallResult res = sehInvokeHr([&] {
        return src->QueryInterface(__uuidof(T), reinterpret_cast<void**>(&raw));
    });
    out.attach(raw);
    return res;
}

class GraphicsCapture {
    using IFramePool = ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePool;
    using IFramePoolStatics2 = ABI::Windows::Graphics::Capture::IDirect3D11CaptureFramePoolStatics2;
    using ICaptureItem = ABI::Windows::Graphics::Capture::IGraphicsCaptureItem;
    using ICaptureFrame = ABI::Windows::Graphics::Capture::IDirect3D11CaptureFrame;
    using ICaptureSession = ABI::Windows::Graphics::Capture::IGraphicsCaptureSession;
    using ICaptureSession2 = ABI::Windows::Graphics::Capture::IGraphicsCaptureSession2;
    using ICaptureSession3 = ABI::Windows::Graphics::Capture::IGraphicsCaptureSession3;
    struct __declspec(uuid("67C0EA62-1F85-5061-925A-239BE0AC09CB")) ICaptureSession5 : public IInspectable {
        virtual HRESULT STDMETHODCALLTYPE get_MinUpdateInterval(ABI::Windows::Foundation::TimeSpan* value) = 0;
        virtual HRESULT STDMETHODCALLTYPE put_MinUpdateInterval(ABI::Windows::Foundation::TimeSpan value) = 0;
    };
    using IFrameArrivedHandler = ABI::Windows::Foundation::ITypedEventHandler<
        ABI::Windows::Graphics::Capture::Direct3D11CaptureFramePool*, IInspectable*>;

    class FrameArrivedHandler final : public IFrameArrivedHandler, public IAgileObject {
        std::atomic<ULONG> refs_{1};
        HANDLE event_ = nullptr;
    public:
        explicit FrameArrivedHandler(HANDLE ev) noexcept : event_(ev) {}
        ~FrameArrivedHandler() {
            if (event_) CloseHandle(event_);
        }
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (!ppv) return E_POINTER;
            if (riid == __uuidof(IUnknown) || riid == __uuidof(IFrameArrivedHandler)) {
                *ppv = static_cast<IFrameArrivedHandler*>(this);
                AddRef();
                return S_OK;
            }
            if (riid == __uuidof(IAgileObject)) {
                *ppv = static_cast<IAgileObject*>(this);
                AddRef();
                return S_OK;
            }
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        ULONG STDMETHODCALLTYPE AddRef() override {
            return refs_.fetch_add(1, std::memory_order_relaxed) + 1;
        }
        ULONG STDMETHODCALLTYPE Release() override {
            ULONG n = refs_.fetch_sub(1, std::memory_order_acq_rel) - 1;
            if (n == 0) delete this;
            return n;
        }
        HRESULT STDMETHODCALLTYPE Invoke(IFramePool*, IInspectable*) override {
            if (event_) SetEvent(event_);
            return S_OK;
        }
    };

    ComPtr<IFramePool> pool_;
    ComPtr<ICaptureSession> session_;
    ComPtr<IFrameArrivedHandler> handler_;
    HANDLE frameEvent_ = nullptr;
    EventRegistrationToken frameArrivedToken_{};
    bool hasToken_ = false;
    bool cursorEnabled_ = false;

    static void closeClosable(IUnknown* obj) noexcept {
        sehCloseClosable(obj);
    }

    void cleanup() noexcept {
        if (pool_ && hasToken_) {
            IFramePool* rawPool = pool_.Get();
            const EventRegistrationToken token = frameArrivedToken_;
            frameArrivedToken_ = {};
            hasToken_ = false;
            sehInvokeHr([&] { return rawPool->remove_FrameArrived(token); });
        }
        if (session_) {
            ICaptureSession* rawSession = session_.Detach();
            sehCloseClosable(rawSession);
            sehRelease(rawSession);
        }
        if (pool_) {
            IFramePool* rawPool = pool_.Detach();
            sehCloseClosable(rawPool);
            sehRelease(rawPool);
        }
        frameEvent_ = nullptr;
        handler_.Reset();
    }

    GraphicsCapture() = default;

    bool init(HMONITOR monitor, ID3D11Device* device, HWND window, bool showCursor, bool requireBorderless,
              std::string* err, bool* unsupportedOut = nullptr, bool hdr = false) {
        if (unsupportedOut) *unsupportedOut = false;
        cursorEnabled_ = showCursor;
        auto fail = [&](const char* op, HRESULT hr) {
            setHrError(hr, op, err);
            cleanup();
            return false;
        };
        auto failSeh = [&](const char* op, const SehCallResult& res) {
            if (err) {
                char message[200];
                std::snprintf(message, sizeof(message), "%s (SEH 0x%08lx)", op,
                              static_cast<unsigned long>(res.exceptionCode));
                *err = message;
            }
            cleanup();
            return false;
        };

        HSTRING_HEADER itemClassHdr{};
        HSTRING itemClass = nullptr;
        HRESULT hr = WindowsCreateStringReference(
            RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem,
            static_cast<UINT32>(wcslen(RuntimeClass_Windows_Graphics_Capture_GraphicsCaptureItem)),
            &itemClassHdr, &itemClass);
        if (FAILED(hr)) return fail("WGC item class string", hr);

        IGraphicsCaptureItemInterop* rawInterop = nullptr;
        auto seh = sehInvokeHr([&] {
            return RoGetActivationFactory(itemClass, __uuidof(IGraphicsCaptureItemInterop),
                                          reinterpret_cast<void**>(&rawInterop));
        });
        SehComPtr<IGraphicsCaptureItemInterop> interop;
        interop.attach(rawInterop);
        if (seh.caught) return failSeh("WGC activation factory", seh);
        hr = seh.hr;
        if (FAILED(hr)) {
            if (unsupportedOut && hr == REGDB_E_CLASSNOTREG) *unsupportedOut = true;
            return fail("WGC activation factory", hr);
        }

        ICaptureItem* rawItem = nullptr;
        seh = sehInvokeHr([&] {
            return window
                ? interop->CreateForWindow(window, __uuidof(ICaptureItem), reinterpret_cast<void**>(&rawItem))
                : interop->CreateForMonitor(monitor, __uuidof(ICaptureItem), reinterpret_cast<void**>(&rawItem));
        });
        SehComPtr<ICaptureItem> item;
        item.attach(rawItem);
        if (seh.caught) return failSeh("WGC create capture item", seh);
        hr = seh.hr;
        if (FAILED(hr) || !item) return fail("WGC create capture item", FAILED(hr) ? hr : E_FAIL);

        ComPtr<IDXGIDevice> dxgi;
        hr = device->QueryInterface(IID_PPV_ARGS(&dxgi));
        if (FAILED(hr)) return fail("WGC QueryInterface IDXGIDevice", hr);

        IInspectable* rawInspectable = nullptr;
        seh = sehInvokeHr([&] {
            return CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), &rawInspectable);
        });
        SehComPtr<IInspectable> inspectable;
        inspectable.attach(rawInspectable);
        if (seh.caught) return failSeh("WGC CreateDirect3D11DeviceFromDXGIDevice", seh);
        hr = seh.hr;
        if (FAILED(hr) || !inspectable) return fail("WGC CreateDirect3D11DeviceFromDXGIDevice", FAILED(hr) ? hr : E_FAIL);

        SehComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice> d3dDevice;
        seh = sehQueryInterface(inspectable.get(), d3dDevice);
        if (seh.caught) return failSeh("WGC IDirect3DDevice", seh);
        hr = seh.hr;
        if (FAILED(hr) || !d3dDevice) return fail("WGC IDirect3DDevice", FAILED(hr) ? hr : E_FAIL);

        ABI::Windows::Graphics::SizeInt32 size{};
        seh = sehInvokeHr([&] { return item->get_Size(&size); });
        if (seh.caught) return failSeh("WGC item size", seh);
        hr = seh.hr;
        if (FAILED(hr)) return fail("WGC item size", hr);

        HSTRING_HEADER poolClassHdr{};
        HSTRING poolClass = nullptr;
        hr = WindowsCreateStringReference(
            RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool,
            static_cast<UINT32>(wcslen(RuntimeClass_Windows_Graphics_Capture_Direct3D11CaptureFramePool)),
            &poolClassHdr, &poolClass);
        if (FAILED(hr)) return fail("WGC pool class string", hr);

        IFramePoolStatics2* rawPoolStatics = nullptr;
        seh = sehInvokeHr([&] {
            return RoGetActivationFactory(poolClass, __uuidof(IFramePoolStatics2),
                                          reinterpret_cast<void**>(&rawPoolStatics));
        });
        SehComPtr<IFramePoolStatics2> poolStatics;
        poolStatics.attach(rawPoolStatics);
        if (seh.caught) return failSeh("WGC pool factory", seh);
        hr = seh.hr;
        if (FAILED(hr)) {
            if (unsupportedOut && hr == REGDB_E_CLASSNOTREG) *unsupportedOut = true;
            return fail("WGC pool factory", hr);
        }

        const auto pixelFormat = hdr
            ? ABI::Windows::Graphics::DirectX::DirectXPixelFormat_R16G16B16A16Float
            : ABI::Windows::Graphics::DirectX::DirectXPixelFormat_B8G8R8A8UIntNormalized;
        IFramePool* rawPool = nullptr;
        seh = sehInvokeHr([&] {
            return poolStatics->CreateFreeThreaded(
                d3dDevice.get(),
                pixelFormat,
                3, size, &rawPool);
        });
        pool_.Attach(rawPool);
        if (seh.caught) return failSeh("WGC CreateFreeThreaded", seh);
        hr = seh.hr;
        if (FAILED(hr) || !pool_) return fail("WGC CreateFreeThreaded", FAILED(hr) ? hr : E_FAIL);

        ICaptureSession* rawSession = nullptr;
        seh = sehInvokeHr([&] {
            return pool_->CreateCaptureSession(item.get(), &rawSession);
        });
        session_.Attach(rawSession);
        if (seh.caught) return failSeh("WGC CreateCaptureSession", seh);
        hr = seh.hr;
        if (FAILED(hr) || !session_) return fail("WGC CreateCaptureSession", FAILED(hr) ? hr : E_FAIL);

        SehComPtr<ICaptureSession5> session5;
        seh = sehQueryInterface(session_.Get(), session5);
        if (seh.caught) return failSeh("WGC ICaptureSession5", seh);
        if (SUCCEEDED(seh.hr) && session5) {
            sehInvokeHr([&] {
                return session5->put_MinUpdateInterval(ABI::Windows::Foundation::TimeSpan{10000});
            });
        }

        SehComPtr<ICaptureSession2> session2;
        seh = sehQueryInterface(session_.Get(), session2);
        if (seh.caught) return failSeh("WGC ICaptureSession2", seh);
        const bool hasCursorCtrl = SUCCEEDED(seh.hr) && session2;

        SehComPtr<ICaptureSession3> session3;
        seh = sehQueryInterface(session_.Get(), session3);
        if (seh.caught) return failSeh("WGC ICaptureSession3", seh);
        const bool hasBorderCtrl = SUCCEEDED(seh.hr) && session3;
        if (requireBorderless && (!hasCursorCtrl || !hasBorderCtrl)) {
            if (unsupportedOut) *unsupportedOut = true;
            if (err) *err = "WGC borderless cursor control unavailable";
            cleanup();
            return false;
        }
        if (hasCursorCtrl) {
            seh = sehInvokeHr([&] {
                return session2->put_IsCursorCaptureEnabled(showCursor ? TRUE : FALSE);
            });
            if (seh.caught) return failSeh("WGC IsCursorCaptureEnabled", seh);
            hr = seh.hr;
            if (FAILED(hr)) return fail("WGC IsCursorCaptureEnabled", hr);
        }
        if (hasBorderCtrl) {
            seh = sehInvokeHr([&] {
                return session3->put_IsBorderRequired(FALSE);
            });
            if (seh.caught) return failSeh("WGC IsBorderRequired", seh);
            hr = seh.hr;
            if (FAILED(hr)) return fail("WGC IsBorderRequired", hr);
        }

        HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) {
            if (err) *err = "WGC CreateEventW failed";
            cleanup();
            return false;
        }
        handler_.Attach(static_cast<IFrameArrivedHandler*>(new FrameArrivedHandler(event)));
        frameEvent_ = event;
        seh = sehInvokeHr([&] {
            return pool_->add_FrameArrived(handler_.Get(), &frameArrivedToken_);
        });
        if (seh.caught) return failSeh("WGC add_FrameArrived", seh);
        hr = seh.hr;
        if (FAILED(hr)) return fail("WGC add_FrameArrived", hr);
        hasToken_ = true;

        seh = sehInvokeHr([&] { return session_->StartCapture(); });
        if (seh.caught) return failSeh("WGC StartCapture", seh);
        hr = seh.hr;
        if (FAILED(hr)) return fail("WGC StartCapture", hr);
        return true;
    }

public:
    GraphicsCapture(const GraphicsCapture&) = delete;
    GraphicsCapture& operator=(const GraphicsCapture&) = delete;

    static std::unique_ptr<GraphicsCapture> create(HMONITOR monitor, ID3D11Device* device, HWND window = nullptr,
                                                   bool showCursor = false, bool requireBorderless = false,
                                                   std::string* err = nullptr, bool* unsupportedOut = nullptr,
                                                   bool hdr = false) {
        std::unique_ptr<GraphicsCapture> cap(new GraphicsCapture());
        if (!cap->init(monitor, device, window, showCursor, requireBorderless, err, unsupportedOut, hdr)) return nullptr;
        return cap;
    }

    void setCursor(bool enabled) noexcept {
        if (cursorEnabled_ == enabled) return;
        cursorEnabled_ = enabled;
        if (!session_) return;
        ComPtr<ICaptureSession2> session2;
        if (SUCCEEDED(session_.As(&session2)) && session2) {
            session2->put_IsCursorCaptureEnabled(enabled ? TRUE : FALSE);
        }
    }

    template<class F>
    bool read(unsigned timeout, F convert, bool* errorOut = nullptr, std::string* err = nullptr) {
        if (errorOut) *errorOut = false;
        auto tryRead = [&]() -> bool {
            ComPtr<ICaptureFrame> frame;
            HRESULT hr = pool_->TryGetNextFrame(&frame);
            if (FAILED(hr)) {
                if (errorOut) *errorOut = true;
                setHrError(hr, "WGC TryGetNextFrame", err);
                return false;
            }
            if (!frame) return false;
            // Drain queued frames and keep the newest one.
            for (;;) {
                ComPtr<ICaptureFrame> newer;
                hr = pool_->TryGetNextFrame(&newer);
                if (FAILED(hr)) {
                    closeClosable(frame.Get());
                    if (errorOut) *errorOut = true;
                    setHrError(hr, "WGC TryGetNextFrame", err);
                    return false;
                }
                if (!newer) break;
                closeClosable(frame.Get());
                frame = std::move(newer);
            }
            ComPtr<ABI::Windows::Graphics::DirectX::Direct3D11::IDirect3DSurface> surface;
            hr = frame->get_Surface(&surface);
            if (FAILED(hr) || !surface) {
                closeClosable(frame.Get());
                if (errorOut) *errorOut = true;
                setHrError(FAILED(hr) ? hr : E_FAIL, "WGC frame surface", err);
                return false;
            }
            ComPtr<Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess> access;
            hr = surface.As(&access);
            if (FAILED(hr) || !access) {
                closeClosable(frame.Get());
                if (errorOut) *errorOut = true;
                setHrError(FAILED(hr) ? hr : E_FAIL, "WGC surface DXGI access", err);
                return false;
            }
            ComPtr<ID3D11Texture2D> texture;
            hr = access->GetInterface(IID_PPV_ARGS(&texture));
            if (FAILED(hr) || !texture) {
                closeClosable(frame.Get());
                if (errorOut) *errorOut = true;
                setHrError(FAILED(hr) ? hr : E_FAIL, "WGC surface texture", err);
                return false;
            }
            ABI::Windows::Graphics::SizeInt32 contentSize{};
            hr = frame->get_ContentSize(&contentSize);
            if (FAILED(hr)) {
                closeClosable(frame.Get());
                if (errorOut) *errorOut = true;
                setHrError(hr, "WGC frame ContentSize", err);
                return false;
            }
            convert(texture.Get(), contentSize);
            closeClosable(frame.Get());
            return true;
        };

        if (tryRead()) return true;
        if ((errorOut && *errorOut) || timeout == 0) return false;
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout);
        while (true) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= end) break;
            const auto remaining = static_cast<DWORD>(
                std::chrono::ceil<std::chrono::milliseconds>(end - now).count());
            const DWORD wait = WaitForSingleObject(frameEvent_, remaining);
            if (tryRead()) return true;
            if ((errorOut && *errorOut) || wait != WAIT_OBJECT_0) break;
        }
        return false;
    }

    ~GraphicsCapture() {
        cleanup();
    }
};
} // namespace tv
