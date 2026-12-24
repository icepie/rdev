#include "../host/media/GraphicsCapture.h"

#include <cstdio>
#include <cstdlib>

using namespace tv;

static int g_checks = 0;

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

static constexpr DWORD kMsvcCxxException = 0xE06D7363u;

static HRESULT raiseCxxException(void*) {
    RaiseException(kMsvcCxxException, EXCEPTION_NONCONTINUABLE, 0, nullptr);
    return S_OK;
}

static void testSehCatchesMsvcCxxException() {
    const SehCallResult res = sehCallHr(&raiseCxxException, nullptr);
    CHECK(res.caught);
    CHECK(res.exceptionCode == kMsvcCxxException);
    CHECK(FAILED(res.hr));
}

static void testSehInvokeCatchesAndPassesThrough() {
    int calls = 0;
    const SehCallResult ok = sehInvokeHr([&]() -> HRESULT {
        ++calls;
        return S_OK;
    });
    CHECK(calls == 1);
    CHECK(!ok.caught);
    CHECK(ok.exceptionCode == 0);
    CHECK(ok.hr == S_OK);

    const SehCallResult failed = sehInvokeHr([&]() -> HRESULT {
        ++calls;
        return E_ACCESSDENIED;
    });
    CHECK(calls == 2);
    CHECK(!failed.caught);
    CHECK(failed.exceptionCode == 0);
    CHECK(failed.hr == E_ACCESSDENIED);

    const SehCallResult thrown = sehInvokeHr([&]() -> HRESULT {
        ++calls;
        RaiseException(kMsvcCxxException, EXCEPTION_NONCONTINUABLE, 0, nullptr);
        return S_OK;
    });
    CHECK(calls == 3);
    CHECK(thrown.caught);
    CHECK(thrown.exceptionCode == kMsvcCxxException);
    CHECK(FAILED(thrown.hr));
}

struct ThrowingClosable final : ABI::Windows::Foundation::IClosable {
    ULONG refs = 1;
    int closeCalls = 0;
    int releaseCalls = 0;
    bool throwOnClose = true;
    bool throwOnRelease = false;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IInspectable) ||
            riid == __uuidof(ABI::Windows::Foundation::IClosable)) {
            *ppv = static_cast<ABI::Windows::Foundation::IClosable*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        ++releaseCalls;
        if (throwOnRelease) {
            RaiseException(kMsvcCxxException, EXCEPTION_NONCONTINUABLE, 0, nullptr);
        }
        return --refs;
    }
    HRESULT STDMETHODCALLTYPE GetIids(ULONG*, IID**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetRuntimeClassName(HSTRING*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetTrustLevel(TrustLevel*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Close() override {
        ++closeCalls;
        if (throwOnClose) {
            RaiseException(kMsvcCxxException, EXCEPTION_NONCONTINUABLE, 0, nullptr);
        }
        return S_OK;
    }
};

static void testCloseClosableAndReleaseSurviveExceptions() {
    ThrowingClosable obj;
    sehCloseClosable(&obj);
    CHECK(obj.closeCalls == 1);
    CHECK(obj.releaseCalls == 1);
    CHECK(obj.refs == 1);

    obj.throwOnRelease = true;
    {
        SehComPtr<ABI::Windows::Foundation::IClosable> guarded;
        guarded.attach(&obj);
    }
    CHECK(obj.releaseCalls == 2);
}

int main() {
    testSehCatchesMsvcCxxException();
    testSehInvokeCatchesAndPassesThrough();
    testCloseClosableAndReleaseSurviveExceptions();
    std::printf("test_wgc_seh: %d checks passed\n", g_checks);
    return 0;
}
