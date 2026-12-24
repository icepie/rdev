#include "../host/media/Encoder.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <objbase.h>
#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace tv;

static std::atomic<int> g_checks{0};

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        ++g_checks;                                                                      \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
            std::exit(1);                                                                \
        }                                                                                \
    } while (0)

namespace {

class MockAsyncMft final : public IMFTransform, public IMFMediaEventGenerator, public IMFShutdown {
public:
    std::atomic<ULONG> refs{1};
    std::mutex mu;
    ComPtr<IMFAsyncCallback> pendingCallback;
    ComPtr<IUnknown> pendingState;
    MediaEventType nextEvent = MEUnknown;
    bool hasNextEvent = false;
    std::atomic<int> beginGetEventCalls{0};
    std::atomic<int> endGetEventCalls{0};
    std::atomic<int> processInputCalls{0};
    std::atomic<int> drainMessages{0};
    std::atomic<int> shutdownCalls{0};

    std::mutex blockMu;
    std::condition_variable blockCv;
    bool blockProcessOutput = false;
    bool enteredProcessOutput = false;
    bool releaseProcessOutput = false;

    void firePendingEvent(MediaEventType type) {
        ComPtr<IMFAsyncCallback> cb;
        ComPtr<IUnknown> state;
        {
            std::lock_guard lk(mu);
            cb = std::move(pendingCallback);
            state = std::move(pendingState);
            nextEvent = type;
            hasNextEvent = true;
        }
        if (!cb) return;
        ComPtr<IMFAsyncResult> ar;
        CHECK(SUCCEEDED(MFCreateAsyncResult(nullptr, cb.Get(), state.Get(), &ar)));
        cb->Invoke(ar.Get());
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IMFTransform)) {
            *ppv = static_cast<IMFTransform*>(this);
        } else if (riid == __uuidof(IMFMediaEventGenerator)) {
            *ppv = static_cast<IMFMediaEventGenerator*>(this);
        } else if (riid == __uuidof(IMFShutdown)) {
            *ppv = static_cast<IMFShutdown*>(this);
        } else {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = refs.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0) delete this;
        return n;
    }

    // IMFMediaEventGenerator
    HRESULT STDMETHODCALLTYPE GetEvent(DWORD, IMFMediaEvent**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE BeginGetEvent(IMFAsyncCallback* cb, IUnknown* state) override {
        if (!cb) return E_POINTER;
        ++beginGetEventCalls;
        std::lock_guard lk(mu);
        pendingCallback = cb;
        pendingState = state;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE EndGetEvent(IMFAsyncResult*, IMFMediaEvent** outEvent) override {
        if (!outEvent) return E_POINTER;
        ++endGetEventCalls;
        MediaEventType type = MEUnknown;
        {
            std::lock_guard lk(mu);
            if (!hasNextEvent) return MF_E_NO_EVENTS_AVAILABLE;
            type = nextEvent;
            hasNextEvent = false;
        }
        return MFCreateMediaEvent(type, GUID_NULL, S_OK, nullptr, outEvent);
    }
    HRESULT STDMETHODCALLTYPE QueueEvent(MediaEventType, REFGUID, HRESULT, const PROPVARIANT*) override {
        return E_NOTIMPL;
    }

    // IMFShutdown
    HRESULT STDMETHODCALLTYPE Shutdown() override {
        ++shutdownCalls;
        // Intentionally do NOT invoke pendingCallback, simulating a wedged driver MFT.
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetShutdownStatus(MFSHUTDOWN_STATUS* status) override {
        if (!status) return E_POINTER;
        *status = shutdownCalls.load() > 0 ? MFSHUTDOWN_COMPLETED : MFSHUTDOWN_INITIATED;
        return S_OK;
    }

    // IMFTransform
    HRESULT STDMETHODCALLTYPE GetStreamLimits(DWORD*, DWORD*, DWORD*, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetStreamCount(DWORD* in, DWORD* out) override {
        if (in) *in = 1;
        if (out) *out = 1;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetStreamIDs(DWORD, DWORD*, DWORD, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetInputStreamInfo(DWORD, MFT_INPUT_STREAM_INFO*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetOutputStreamInfo(DWORD, MFT_OUTPUT_STREAM_INFO*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetAttributes(IMFAttributes**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetInputStreamAttributes(DWORD, IMFAttributes**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetOutputStreamAttributes(DWORD, IMFAttributes**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DeleteInputStream(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE AddInputStreams(DWORD, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetInputAvailableType(DWORD, DWORD, IMFMediaType**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetOutputAvailableType(DWORD, DWORD, IMFMediaType**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetInputType(DWORD, IMFMediaType*, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE SetOutputType(DWORD, IMFMediaType*, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE GetInputCurrentType(DWORD, IMFMediaType**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetOutputCurrentType(DWORD, IMFMediaType**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetInputStatus(DWORD, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetOutputStatus(DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetOutputBounds(LONGLONG, LONGLONG) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE ProcessEvent(DWORD, IMFMediaEvent*) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ProcessMessage(MFT_MESSAGE_TYPE msg, ULONG_PTR) override {
        if (msg == MFT_MESSAGE_COMMAND_DRAIN) ++drainMessages;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ProcessInput(DWORD, IMFSample*, DWORD) override {
        ++processInputCalls;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE ProcessOutput(DWORD, DWORD, MFT_OUTPUT_DATA_BUFFER*, DWORD*) override {
        std::unique_lock lk(blockMu);
        if (blockProcessOutput) {
            enteredProcessOutput = true;
            blockCv.notify_all();
            blockCv.wait(lk, [&] { return releaseProcessOutput; });
        }
        return MF_E_TRANSFORM_NEED_MORE_INPUT;
    }
};

} // namespace

namespace tv {
struct EncoderTestAccess {
    static bool attachMock(Encoder& enc, MockAsyncMft* mock, int width, int height,
                           unsigned inputTimeoutMs, std::string* err) {
        enc.async_ = true;
        enc.software_ = true;
        enc.width_ = width;
        enc.height_ = height;
        enc.fps_ = 30;
        enc.inputTimeoutMs_ = inputTimeoutMs;
        enc.st_->mft = static_cast<IMFTransform*>(mock);
        enc.st_->events = static_cast<IMFMediaEventGenerator*>(mock);
        enc.st_->shutdown = static_cast<IMFShutdown*>(mock);
        enc.st_->outBufferSize = 1024 * 1024;
        return enc.startAsyncEvents(err);
    }
};
} // namespace tv

static void testHungInputCreditTimesOutAndDestroysFast() {
    ComPtr<MockAsyncMft> mock;
    mock.Attach(new MockAsyncMft());
    std::vector<uint8_t> nv12(64 * 64 * 3 / 2, 0x80);

    auto enc = std::make_unique<Encoder>();
    std::string err;
    CHECK(EncoderTestAccess::attachMock(*enc, mock.Get(), 64, 64, 100, &err));
    CHECK(mock->beginGetEventCalls.load() == 1);

    const bool ok = enc->encodeNv12(nv12.data(), 0, true, &err);
    CHECK(!ok);
    CHECK(err.find("Timed out waiting for async encoder input") != std::string::npos);

    const auto t0 = std::chrono::steady_clock::now();
    enc.reset();
    const auto destroyMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0);
    CHECK(destroyMs.count() < 200);
    CHECK(mock->drainMessages.load() == 0);
    CHECK(mock->shutdownCalls.load() == 1);
}

static void testHungOutputTimesOutAndDestroysFast() {
    ComPtr<MockAsyncMft> mock;
    mock.Attach(new MockAsyncMft());
    std::vector<uint8_t> nv12(64 * 64 * 3 / 2, 0x80);

    auto enc = std::make_unique<Encoder>();
    std::string err;
    CHECK(EncoderTestAccess::attachMock(*enc, mock.Get(), 64, 64, 200, &err));
    CHECK(mock->beginGetEventCalls.load() == 1);

    // Emit one input credit; mock will never emit METransformHaveOutput or METransformDrainComplete.
    mock->firePendingEvent(METransformNeedInput);
    CHECK(mock->endGetEventCalls.load() == 1);
    CHECK(mock->beginGetEventCalls.load() == 2);

    CHECK(enc->encodeNv12(nv12.data(), 0, true, &err));
    CHECK(mock->processInputCalls.load() == 1);

    std::string waitErr;
    CHECK(!enc->waitPending(80, &waitErr));
    CHECK(waitErr.find("Timed out waiting for pending encoder output") != std::string::npos);

    std::string drainErr;
    CHECK(!enc->drain(80, &drainErr));
    CHECK(drainErr.find("Timed out draining encoder") != std::string::npos);

    const int drainsBeforeDestroy = mock->drainMessages.load();
    const auto t0 = std::chrono::steady_clock::now();
    enc.reset();
    const auto destroyMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0);
    CHECK(destroyMs.count() < 200);
    // ~Encoder() must skip redundant COMMAND_DRAIN after timeout.
    CHECK(mock->drainMessages.load() == drainsBeforeDestroy);
    CHECK(mock->shutdownCalls.load() == 1);
}

static void testLateCallbackAfterDestroyIsSafe() {
    ComPtr<MockAsyncMft> mock;
    mock.Attach(new MockAsyncMft());

    {
        Encoder enc;
        std::string err;
        CHECK(EncoderTestAccess::attachMock(enc, mock.Get(), 64, 64, 100, &err));
        CHECK(mock->beginGetEventCalls.load() == 1);
    }
    CHECK(mock->shutdownCalls.load() == 1);
    CHECK(mock->endGetEventCalls.load() == 0);

    // Simulate a buggy MFT firing its captured callback after Encoder has already been destroyed.
    mock->firePendingEvent(METransformNeedInput);
    CHECK(mock->endGetEventCalls.load() == 0);
}

static void testHungProcessOutputDestroysAndCleansUpAfterUnblock() {
    ComPtr<MockAsyncMft> mock;
    mock.Attach(new MockAsyncMft());
    mock->blockProcessOutput = true;
    std::vector<uint8_t> nv12(64 * 64 * 3 / 2, 0x80);

    auto enc = std::make_unique<Encoder>();
    std::string err;
    CHECK(EncoderTestAccess::attachMock(*enc, mock.Get(), 64, 64, 200, &err));

    mock->firePendingEvent(METransformNeedInput);
    CHECK(enc->encodeNv12(nv12.data(), 0, true, &err));

    std::thread worker([&] {
        mock->firePendingEvent(METransformHaveOutput);
    });
    {
        std::unique_lock lk(mock->blockMu);
        CHECK(mock->blockCv.wait_for(lk, std::chrono::seconds(2), [&] {
            return mock->enteredProcessOutput;
        }));
    }

    std::string waitErr;
    CHECK(!enc->waitPending(60, &waitErr));

    const auto t0 = std::chrono::steady_clock::now();
    enc.reset();
    const auto destroyMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0);
    CHECK(destroyMs.count() < 350);
    CHECK(mock->shutdownCalls.load() == 0);

    {
        std::lock_guard lk(mock->blockMu);
        mock->releaseProcessOutput = true;
    }
    mock->blockCv.notify_all();
    worker.join();

    CHECK(mock->shutdownCalls.load() == 1);
}

int main() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    CHECK(SUCCEEDED(comHr) || comHr == RPC_E_CHANGED_MODE);
    CHECK(SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_LITE)));

    testHungInputCreditTimesOutAndDestroysFast();
    testHungOutputTimesOutAndDestroysFast();
    testLateCallbackAfterDestroyIsSafe();
    testHungProcessOutputDestroysAndCleansUpAfterUnblock();

    MFShutdown();
    if (SUCCEEDED(comHr)) CoUninitialize();
    std::printf("PASS test_encoder_async (%d checks)\n", g_checks.load());
    return 0;
}
