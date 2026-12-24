#include "Encoder.h"
#include <codecapi.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <objbase.h>
#include <algorithm>
#include <cstring>

namespace tv {
namespace {

// {9A3E2D4B-6C15-4D88-9F42-51B7D08A2E31}
constexpr GUID kTextureLeaseKey = {
    0x9a3e2d4b, 0x6c15, 0x4d88, {0x9f, 0x42, 0x51, 0xb7, 0xd0, 0x8a, 0x2e, 0x31}
};

} // namespace

struct Encoder::AsyncEventCallback final : IMFAsyncCallback {
    std::atomic<ULONG> refs{1};
    std::weak_ptr<Encoder::AsyncState> state;

    explicit AsyncEventCallback(std::weak_ptr<Encoder::AsyncState> st) : state(std::move(st)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == __uuidof(IMFAsyncCallback)) {
            *ppv = static_cast<IMFAsyncCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs.fetch_add(1, std::memory_order_relaxed) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = refs.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (n == 0) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE GetParameters(DWORD* pdwFlags, DWORD* pdwQueue) override {
        if (!pdwFlags || !pdwQueue) return E_POINTER;
        *pdwFlags = 0;
        *pdwQueue = MFASYNC_CALLBACK_QUEUE_MULTITHREADED;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult* result) override {
        if (auto st = state.lock()) {
            Encoder::onAsyncEvent(st, this, result);
        }
        return S_OK;
    }
};

void Encoder::recordAsyncError(AsyncState& st, HRESULT hr, const char* op) {
    std::string msg;
    requireHr(hr, op, &msg);
    {
        std::lock_guard lk(st.stateMutex);
        if (!st.hasAsyncError) {
            st.hasAsyncError = true;
            st.asyncErrorMsg = std::move(msg);
        }
    }
    st.stateCv.notify_all();
}

bool Encoder::startAsyncEvents(std::string* err) {
    if (!st_ || !st_->events) {
        if (err) *err = "Missing async event generator";
        return false;
    }
    ComPtr<IMFAsyncCallback> cb;
    cb.Attach(new AsyncEventCallback(st_));
    if (!requireHr(st_->events->BeginGetEvent(cb.Get(), nullptr), "BeginGetEvent", err)) return false;
    eventCallback_ = std::move(cb);
    return true;
}

void Encoder::onAsyncEvent(const std::shared_ptr<AsyncState>& st, IMFAsyncCallback* self, IMFAsyncResult* result) {
    {
        std::lock_guard lk(st->stateMutex);
        if (st->stopping.load(std::memory_order_acquire)) return;
        ++st->activeInvokes;
    }
    struct InvokeGuard {
        AsyncState& s;
        ~InvokeGuard() {
            {
                std::lock_guard lk(s.stateMutex);
                --s.activeInvokes;
            }
            s.stateCv.notify_all();
        }
    } guard{*st};

    ComPtr<IMFMediaEvent> evt;
    HRESULT hr = st->events->EndGetEvent(result, &evt);
    if (FAILED(hr)) {
        if (!st->stopping.load(std::memory_order_acquire) && hr != MF_E_SHUTDOWN) {
            recordAsyncError(*st, hr, "EndGetEvent");
        }
        return;
    }
    MediaEventType type = MEUnknown;
    hr = evt->GetType(&type);
    if (FAILED(hr)) {
        if (!st->stopping.load(std::memory_order_acquire)) recordAsyncError(*st, hr, "GetEvent type");
        return;
    }
    if (type == METransformNeedInput) {
        {
            std::lock_guard lk(st->stateMutex);
            ++st->inputCredits;
        }
        st->stateCv.notify_all();
    } else if (type == METransformHaveOutput) {
        if (!st->stopping.load(std::memory_order_acquire)) {
            std::string drainErr;
            if (!drainOutput(*st, &drainErr)) {
                {
                    std::lock_guard lk(st->stateMutex);
                    if (!st->hasAsyncError) {
                        st->hasAsyncError = true;
                        st->asyncErrorMsg = drainErr.empty() ? "ProcessOutput failed" : std::move(drainErr);
                    }
                }
                st->stateCv.notify_all();
                return;
            }
        }
    } else if (type == METransformDrainComplete) {
        {
            std::lock_guard lk(st->stateMutex);
            st->drainComplete = true;
        }
        st->stateCv.notify_all();
    } else if (type == MEError) {
        HRESULT errHr = E_FAIL;
        evt->GetStatus(&errHr);
        recordAsyncError(*st, errHr, "Async MFT error event");
        return;
    }

    if (!st->stopping.load(std::memory_order_acquire)) {
        hr = st->events->BeginGetEvent(self, nullptr);
        if (FAILED(hr) && !st->stopping.load(std::memory_order_acquire) && hr != MF_E_SHUTDOWN) {
            recordAsyncError(*st, hr, "BeginGetEvent");
        }
    }
}

bool Encoder::waitPending(unsigned timeoutMs, std::string* err) {
    if (!async_) return true;
    std::unique_lock lk(st_->stateMutex);
    const bool done = st_->stateCv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] {
        return st_->pendingOutputs == 0 || st_->hasAsyncError || st_->stopping.load(std::memory_order_acquire);
    });
    if (st_->hasAsyncError) {
        if (err) *err = st_->asyncErrorMsg;
        return false;
    }
    if (!done) {
        st_->timedOut = true;
        if (err) *err = "Timed out waiting for pending encoder output";
        return false;
    }
    return true;
}

bool Encoder::drain(unsigned timeoutMs, std::string* err) {
    if (!st_->mft) return true;
    if (async_) {
        {
            std::lock_guard lk(st_->stateMutex);
            st_->drainComplete = false;
        }
        {
            std::lock_guard lk(st_->mftMutex);
            st_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            st_->mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        }
        std::unique_lock lk(st_->stateMutex);
        const bool done = st_->stateCv.wait_for(lk, std::chrono::milliseconds(timeoutMs), [&] {
            return st_->drainComplete || st_->hasAsyncError || st_->stopping.load(std::memory_order_acquire);
        });
        if (st_->hasAsyncError) {
            if (err) *err = st_->asyncErrorMsg;
            return false;
        }
        if (!done && st_->pendingOutputs > 0) {
            st_->timedOut = true;
            if (err) *err = "Timed out draining encoder";
            return false;
        }
        return true;
    }
    {
        std::lock_guard lk(st_->mftMutex);
        st_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        st_->mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    }
    for (;;) {
        bool got = false;
        if (!drainOutput(*st_, err, &got)) return false;
        if (!got) break;
    }
    return true;
}

bool Encoder::drainOutput(AsyncState& st, std::string* err, bool* producedOut) {
    if (producedOut) *producedOut = false;
    ComPtr<IMFSample> sample;
    {
        std::lock_guard lk(st.mftMutex);
        if (st.stopping.load(std::memory_order_acquire) || !st.mft) return true;
        for (int attempt = 0; attempt < 2; ++attempt) {
            MFT_OUTPUT_DATA_BUFFER outBuf{};
            outBuf.dwStreamID = st.outStreamId;
            if (!st.providesSamples) {
                if (!st.outSample || !st.outBuffer || st.outBufferCap < st.outBufferSize) {
                    st.outSample.Reset();
                    st.outBuffer.Reset();
                    st.outBufferCap = 0;
                    ComPtr<IMFSample> newSample;
                    if (!requireHr(MFCreateSample(&newSample), "Create output sample", err)) return false;
                    ComPtr<IMFMediaBuffer> newBuf;
                    if (!requireHr(MFCreateMemoryBuffer(st.outBufferSize, &newBuf), "Create output buffer", err)) return false;
                    if (!requireHr(newSample->AddBuffer(newBuf.Get()), "Add output buffer", err)) return false;
                    st.outSample = std::move(newSample);
                    st.outBuffer = std::move(newBuf);
                    st.outBufferCap = st.outBufferSize;
                } else {
                    st.outSample->DeleteAllItems();
                    st.outSample->SetSampleFlags(0);
                    st.outSample->SetSampleTime(0);
                    st.outSample->SetSampleDuration(0);
                    DWORD bufCount = 0;
                    if (FAILED(st.outSample->GetBufferCount(&bufCount)) || bufCount != 1) {
                        st.outSample->RemoveAllBuffers();
                        if (!requireHr(st.outSample->AddBuffer(st.outBuffer.Get()), "Add output buffer", err)) return false;
                    }
                    st.outBuffer->SetCurrentLength(0);
                }
                outBuf.pSample = st.outSample.Get();
            }
            DWORD status = 0;
            HRESULT hr = st.mft->ProcessOutput(0, 1, &outBuf, &status);
            if (outBuf.pEvents) outBuf.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return true;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                ComPtr<IMFMediaType> newType;
                if (SUCCEEDED(st.mft->GetOutputAvailableType(st.outStreamId, 0, &newType))) {
                    st.mft->SetOutputType(st.outStreamId, newType.Get(), 0);
                    MFT_OUTPUT_STREAM_INFO info{};
                    if (SUCCEEDED(st.mft->GetOutputStreamInfo(st.outStreamId, &info))) {
                        st.providesSamples = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
                        st.outBufferSize = std::max<DWORD>(info.cbSize, 1024 * 1024);
                        if (st.providesSamples) {
                            st.outBuffer.Reset();
                            st.outSample.Reset();
                            st.outBufferCap = 0;
                        }
                    }
                }
                continue;
            }
            if (!requireHr(hr, "ProcessOutput", err)) return false;
            if (st.providesSamples) {
                sample.Attach(outBuf.pSample);
            } else {
                sample = st.outSample;
            }
            break;
        }
    }
    if (!sample) return true;

    LONGLONG sampleTime = 0;
    sample->GetSampleTime(&sampleTime);
    int64_t outPts = sampleTime * 9 / 1000;
    double encodeSeconds = 0.0;
    {
        std::lock_guard lk(st.stateMutex);
        const auto now = std::chrono::steady_clock::now();
        for (auto& e : st.ptsRing) {
            if (e.valid && e.mfTime == sampleTime) {
                outPts = e.pts;
                encodeSeconds = std::chrono::duration<double>(now - e.submitTime).count();
                e.valid = false;
                break;
            }
        }
    }

    ComPtr<IMFMediaBuffer> contig;
    if (!requireHr(sample->ConvertToContiguousBuffer(&contig), "ConvertToContiguousBuffer", err)) return false;
    BYTE* ptr = nullptr;
    DWORD curLen = 0;
    if (!requireHr(contig->Lock(&ptr, nullptr, &curLen), "Lock output buffer", err)) return false;
    UINT32 cleanPoint = 0;
    sample->GetUINT32(MFSampleExtension_CleanPoint, &cleanPoint);
    if (producedOut) *producedOut = true;
    {
        std::lock_guard lk(st.callbackMutex);
        if (!st.stopping.load(std::memory_order_acquire) && st.packetCallback) {
            st.packetCallback(EncodedPacket{ptr, curLen, outPts, cleanPoint != 0, encodeSeconds});
        }
    }
    contig->Unlock();
    {
        std::lock_guard lk(st.stateMutex);
        if (st.pendingOutputs > 0) --st.pendingOutputs;
    }
    st.stateCv.notify_all();
    return true;
}

bool Encoder::createDxgiSurfaceBuffer(ID3D11Texture2D* tex, ComPtr<IMFMediaBuffer>& buffer, std::string* err) {
    if (!requireHr(MFCreateDXGISurfaceBuffer(__uuidof(ID3D11Texture2D), tex, 0, FALSE, &buffer),
                   "MFCreateDXGISurfaceBuffer", err))
        return false;
    ComPtr<IMF2DBuffer> buf2d;
    if (SUCCEEDED(buffer.As(&buf2d))) {
        DWORD len = 0;
        if (SUCCEEDED(buf2d->GetContiguousLength(&len))) buffer->SetCurrentLength(len);
    }
    return true;
}

bool Encoder::acquireSoftwareInput(DWORD nv12Size, ComPtr<IMFSample>& sample,
                                   ComPtr<IMFMediaBuffer>& buffer, std::string* err) {
    if (!async_) {
        bool reusable = false;
        if (swInSample_ && swInBuffer_ && swInBufferSize_ == nv12Size) {
            swInSample_->AddRef();
            const ULONG sampleRefs = swInSample_->Release();
            swInBuffer_->AddRef();
            const ULONG bufferRefs = swInBuffer_->Release();
            DWORD bufCount = 0;
            reusable = (sampleRefs == 1 && bufferRefs == 2 &&
                        SUCCEEDED(swInSample_->GetBufferCount(&bufCount)) && bufCount == 1);
        }
        if (!reusable) {
            swInSample_.Reset();
            swInBuffer_.Reset();
            swInBufferSize_ = 0;
            ComPtr<IMFSample> s;
            ComPtr<IMFMediaBuffer> b;
            if (!requireHr(MFCreateSample(&s), "MFCreateSample", err)) return false;
            if (!requireHr(MFCreateMemoryBuffer(nv12Size, &b), "MFCreateMemoryBuffer", err)) return false;
            if (!requireHr(s->AddBuffer(b.Get()), "Add input buffer", err)) return false;
            swInSample_ = std::move(s);
            swInBuffer_ = std::move(b);
            swInBufferSize_ = nv12Size;
        } else {
            swInSample_->DeleteAllItems();
        }
        sample = swInSample_;
        buffer = swInBuffer_;
        return true;
    }
    if (!requireHr(MFCreateSample(&sample), "MFCreateSample", err)) return false;
    if (!requireHr(MFCreateMemoryBuffer(nv12Size, &buffer), "MFCreateMemoryBuffer", err)) return false;
    if (!requireHr(sample->AddBuffer(buffer.Get()), "Add input buffer", err)) return false;
    return true;
}

bool Encoder::encode(ID3D11Texture2D* texture, int64_t pts, bool key,
                     std::string* err, bool isStaticSettle) {
    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buffer;

    if (software_) {
        const DWORD nv12Size = static_cast<DWORD>(width_ * height_ * 3 / 2);
        if (!acquireSoftwareInput(nv12Size, sample, buffer, err)) return false;
        captureContext_->CopyResource(staging_.Get(), texture);
        D3D11_MAPPED_SUBRESOURCE src{};
        if (!setHrError(captureContext_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &src), "Read fallback frame", err))
            return false;
        BYTE* dst = nullptr;
        HRESULT hr = buffer->Lock(&dst, nullptr, nullptr);
        if (FAILED(hr)) {
            captureContext_->Unmap(staging_.Get(), 0);
            return requireHr(hr, "Lock software buffer", err);
        }
        auto* row = static_cast<const uint8_t*>(src.pData);
        for (int y = 0; y < height_ * 3 / 2; ++y) {
            memcpy(dst + y * width_, row, width_);
            row += src.RowPitch;
        }
        captureContext_->Unmap(staging_.Get(), 0);
        buffer->Unlock();
        buffer->SetCurrentLength(nv12Size);
    } else {
        if (!requireHr(MFCreateSample(&sample), "MFCreateSample", err)) return false;
        ComPtr<ID3D11Texture2D> dstTex;
        if (!acquirePoolTexture(sample.Get(), dstTex, err)) return false;
        if (staging_) {
            captureContext_->CopyResource(staging_.Get(), texture);
            D3D11_MAPPED_SUBRESOURCE src{};
            if (!setHrError(captureContext_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &src), "Read cross-GPU frame", err))
                return false;
            const bool uploaded = uploadNv12ToTexture(
                dstTex.Get(), static_cast<const uint8_t*>(src.pData), src.RowPitch, err);
            captureContext_->Unmap(staging_.Get(), 0);
            if (!uploaded) return false;
        } else {
            context_->CopySubresourceRegion(dstTex.Get(), 0, 0, 0, 0, texture, 0, nullptr);
        }
        if (!createDxgiSurfaceBuffer(dstTex.Get(), buffer, err)) return false;
        if (!requireHr(sample->AddBuffer(buffer.Get()), "Add input buffer", err)) return false;
    }

    return submitSample(sample.Get(), pts, key, err, isStaticSettle);
}

bool Encoder::createPoolTexture(ComPtr<ID3D11Texture2D>& out, std::string* err) {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = static_cast<UINT>(width_);
    td.Height = static_cast<UINT>(height_);
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = hdr_ ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    return requireHr(encodeDevice_->CreateTexture2D(&td, nullptr, &out),
                     hdr_ ? "Create encoder P010 texture" : "Create encoder NV12 texture", err);
}

bool Encoder::acquirePoolTexture(IMFSample* sample, ComPtr<ID3D11Texture2D>& out, std::string* err) {
    if (!context_ || !encodeDevice_) {
        if (err) *err = "Hardware encoder device context not ready";
        return false;
    }
    const size_t n = pool_.size();
    for (size_t i = 0; i < n; ++i) {
        auto& slot = pool_[(poolIndex_ + i) % n];
        if (!slot.token->inUse()) {
            poolIndex_ = (poolIndex_ + i + 1) % n;
            if (!requireHr(sample->SetUnknown(kTextureLeaseKey, slot.token.Get()), "Attach texture lease", err))
                return false;
            out = slot.texture;
            return true;
        }
    }
    ComPtr<ID3D11Texture2D> tex;
    if (!createPoolTexture(tex, err)) return false;
    if (pool_.size() < 16) {
        ComPtr<PoolToken> token;
        token.Attach(new PoolToken());
        if (!requireHr(sample->SetUnknown(kTextureLeaseKey, token.Get()), "Attach texture lease", err))
            return false;
        pool_.push_back({tex, std::move(token)});
        poolIndex_ = 0;
    }
    out = std::move(tex);
    return true;
}

bool Encoder::uploadNv12ToTexture(ID3D11Texture2D* dstTex, const uint8_t* srcData, UINT srcRowPitch, std::string* err) {
    if (!uploadStaging_) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = static_cast<UINT>(width_);
        td.Height = static_cast<UINT>(height_);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = hdr_ ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (!requireHr(encodeDevice_->CreateTexture2D(&td, nullptr, &uploadStaging_),
                       "Create upload staging texture", err))
            return false;
    }
    D3D11_MAPPED_SUBRESOURCE dst{};
    if (!requireHr(context_->Map(uploadStaging_.Get(), 0, D3D11_MAP_WRITE, 0, &dst),
                   "Map upload staging texture", err))
        return false;
    const int rows = height_ * 3 / 2;
    const size_t rowBytes = static_cast<size_t>(width_) * (hdr_ ? 2u : 1u);
    const auto* srcRow = srcData;
    auto* dstRow = static_cast<uint8_t*>(dst.pData);
    for (int y = 0; y < rows; ++y) {
        memcpy(dstRow, srcRow, rowBytes);
        srcRow += srcRowPitch;
        dstRow += dst.RowPitch;
    }
    context_->Unmap(uploadStaging_.Get(), 0);
    context_->CopyResource(dstTex, uploadStaging_.Get());
    return true;
}

bool Encoder::encodeNv12(const uint8_t* nv12, int64_t pts, bool key,
                         std::string* err, bool isStaticSettle) {
    if (!nv12) {
        if (err) *err = "Missing NV12 frame";
        return false;
    }
    ComPtr<IMFSample> sample;
    ComPtr<IMFMediaBuffer> buffer;
    if (software_) {
        const DWORD nv12Size = static_cast<DWORD>(width_ * height_ * 3 / 2);
        if (!acquireSoftwareInput(nv12Size, sample, buffer, err)) return false;
        BYTE* dst = nullptr;
        if (!requireHr(buffer->Lock(&dst, nullptr, nullptr), "Lock software buffer", err)) return false;
        memcpy(dst, nv12, nv12Size);
        buffer->Unlock();
        buffer->SetCurrentLength(nv12Size);
    } else {
        if (!requireHr(MFCreateSample(&sample), "MFCreateSample", err)) return false;
        ComPtr<ID3D11Texture2D> dstTex;
        if (!acquirePoolTexture(sample.Get(), dstTex, err)) return false;
        if (!uploadNv12ToTexture(dstTex.Get(), nv12, static_cast<UINT>(width_), err)) return false;
        if (!createDxgiSurfaceBuffer(dstTex.Get(), buffer, err)) return false;
        if (!requireHr(sample->AddBuffer(buffer.Get()), "Add input buffer", err)) return false;
    }
    return submitSample(sample.Get(), pts, key, err, isStaticSettle);
}

bool Encoder::submitSample(IMFSample* sample, int64_t pts, bool key,
                           std::string* err, bool isStaticSettle) {
    const LONGLONG frameDur = 10000000LL / fps_;
    const LONGLONG maxDur = isStaticSettle
        ? std::max<LONGLONG>(frameDur, 2500000LL)
        : (frameDur * 2LL);
    LONGLONG sampleDur = frameDur;
    LONGLONG mfTime = 0;
    if (hasLastPts_) {
        const int64_t deltaPts = static_cast<int32_t>(static_cast<uint32_t>(pts) - static_cast<uint32_t>(lastPts_));
        if (deltaPts > 0) {
            const LONGLONG elapsed100ns = (deltaPts * 1000LL) / 9LL;
            sampleDur = std::clamp<LONGLONG>(elapsed100ns, frameDur, maxDur);
        }
        mfTime = lastMfTime_ + sampleDur;
    }
    lastPts_ = pts;
    lastMfTime_ = mfTime;
    hasLastPts_ = true;
    if (!requireHr(sample->SetSampleTime(mfTime), "SetSampleTime", err)) return false;
    if (!requireHr(sample->SetSampleDuration(sampleDur), "SetSampleDuration", err)) return false;

    auto applyEffectiveBitrateLocked = [&] {
        if (targetBitrate_ <= 0) return;
        int effectiveBitrate = targetBitrate_;
        if (!vbrRateControl_ && isStaticSettle && sampleDur > frameDur) {
            const int64_t scaled = (static_cast<int64_t>(targetBitrate_) * sampleDur) / frameDur;
            const int64_t cap = std::min<int64_t>(static_cast<int64_t>(targetBitrate_) * 8LL, 100000000LL);
            effectiveBitrate = static_cast<int>(std::clamp<int64_t>(scaled, targetBitrate_, cap));
        }
        if (effectiveBitrate != appliedBitrate_) applyBitrate(effectiveBitrate);
    };

    if (async_) {
        {
            std::unique_lock lk(st_->stateMutex);
            const bool ready = st_->stateCv.wait_for(lk, std::chrono::milliseconds(inputTimeoutMs_), [&] {
                return st_->inputCredits > 0 || st_->hasAsyncError || st_->stopping.load(std::memory_order_acquire);
            });
            if (st_->hasAsyncError) {
                if (err) *err = st_->asyncErrorMsg;
                return false;
            }
            if (st_->stopping.load(std::memory_order_acquire)) {
                if (err) *err = "Encoder stopping";
                return false;
            }
            if (!ready || st_->inputCredits <= 0) {
                st_->timedOut = true;
                if (err) *err = "Timed out waiting for async encoder input";
                return false;
            }
            --st_->inputCredits;
            st_->ptsRing[st_->ptsWrite++ & 63u] = {mfTime, pts, std::chrono::steady_clock::now(), true};
        }
        std::lock_guard mlk(st_->mftMutex);
        applyEffectiveBitrateLocked();
        if (key) setCodecU32(codecApi_.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1);
        if (!requireHr(st_->mft->ProcessInput(inStreamId_, sample, 0), "ProcessInput (async)", err)) return false;
        std::lock_guard slk(st_->stateMutex);
        ++st_->pendingOutputs;
        return true;
    }

    {
        std::lock_guard slk(st_->stateMutex);
        st_->ptsRing[st_->ptsWrite++ & 63u] = {mfTime, pts, std::chrono::steady_clock::now(), true};
    }
    {
        std::lock_guard mlk(st_->mftMutex);
        applyEffectiveBitrateLocked();
        if (key) setCodecU32(codecApi_.Get(), CODECAPI_AVEncVideoForceKeyFrame, 1);
        if (!requireHr(st_->mft->ProcessInput(inStreamId_, sample, 0), "ProcessInput (sync)", err)) return false;
    }
    for (;;) {
        bool got = false;
        if (!drainOutput(*st_, err, &got)) return false;
        if (!got) break;
    }
    return true;
}

} // namespace tv
