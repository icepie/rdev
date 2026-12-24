#include "Encoder.h"
#include <codecapi.h>
#include <d3d10.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
#include <objbase.h>
#include <strmif.h>
#include <wmcodecdsp.h>
#include <algorithm>
#include <cstdio>

namespace tv {
namespace {

bool formatHrErr(HRESULT hr, const char* op, std::string* err) {
    if (SUCCEEDED(hr)) return true;
    if (err) {
        char buf[128];
        std::snprintf(buf, sizeof(buf), "%s (HRESULT 0x%08lX)", op, static_cast<unsigned long>(hr));
        *err = buf;
    }
    return false;
}

std::string wideToUtf8(const wchar_t* w) {
    if (!w || !*w) return {};
    int len = static_cast<int>(wcslen(w));
    int n = WideCharToMultiByte(CP_UTF8, 0, w, len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, len, out.data(), n, nullptr, nullptr);
    return out;
}

void setBool(ICodecAPI* api, const GUID& prop, bool val) {
    if (!api) return;
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BOOL;
    v.boolVal = val ? VARIANT_TRUE : VARIANT_FALSE;
    api->SetValue(&prop, &v);
}

bool adapterInfo(ID3D11Device* device, LUID& outLuid, UINT& outVendorId, std::string* err) {
    ComPtr<IDXGIDevice> dxgi;
    if (!formatHrErr(device->QueryInterface(IID_PPV_ARGS(&dxgi)), "Query IDXGIDevice", err)) return false;
    ComPtr<IDXGIAdapter> adapter;
    if (!formatHrErr(dxgi->GetAdapter(&adapter), "Get DXGI adapter", err)) return false;
    DXGI_ADAPTER_DESC desc{};
    if (!formatHrErr(adapter->GetDesc(&desc), "Get adapter desc", err)) return false;
    outLuid = desc.AdapterLuid;
    outVendorId = desc.VendorId;
    return true;
}

bool ensureMediaFoundation(std::string* err) {
    static std::mutex mfMutex;
    static bool mfReady = false;
    std::lock_guard lk(mfMutex);
    if (mfReady) return true;
    if (!formatHrErr(MFStartup(MF_VERSION, MFSTARTUP_LITE), "MFStartup", err)) return false;
    mfReady = true;
    return true;
}

} // namespace

bool Encoder::requireHr(HRESULT hr, const char* op, std::string* err) {
    return formatHrErr(hr, op, err);
}

void Encoder::setCodecU32(ICodecAPI* api, const GUID& prop, UINT32 val) {
    if (!api) return;
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_UI4;
    v.ulVal = val;
    api->SetValue(&prop, &v);
}

std::vector<std::string> encoders(UINT /*vendor*/, VideoCodec codec) {
    return {codec == VideoCodec::H265 ? "hevc_mf" : "h264_mf"};
}

void Encoder::AsyncState::shutdownMftLocked(bool sentEndOfStream) {
    if (mftShutDown) return;
    mftShutDown = true;
    if (mft) {
        if (!sentEndOfStream) {
            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        }
        mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
        if (dxgiManager) {
            mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, 0);
        }
    }
    if (shutdown) {
        shutdown->Shutdown();
    } else if (mft) {
        ComPtr<IMFShutdown> sd;
        if (SUCCEEDED(mft.As(&sd))) sd->Shutdown();
    }
}

Encoder::AsyncState::~AsyncState() {
    if (!mftShutDown) {
        std::lock_guard lk(mftMutex);
        shutdownMftLocked(false);
    }
    outBuffer.Reset();
    outSample.Reset();
    outBufferCap = 0;
    shutdown.Reset();
    events.Reset();
    mft.Reset();
    dxgiManager.Reset();
}

Encoder::Encoder() : st_(std::make_shared<AsyncState>()) {}

Encoder::~Encoder() {
    if (st_) {
        {
            std::lock_guard lk(st_->callbackMutex);
            st_->packetCallback = {};
        }
        bool shouldDrain = false;
        if (async_ && st_->mft && eventCallback_) {
            std::lock_guard lk(st_->stateMutex);
            shouldDrain = (st_->pendingOutputs > 0 && !st_->hasAsyncError && !st_->timedOut);
            if (shouldDrain) st_->drainComplete = false;
        }
        bool sentEndOfStream = false;
        if (shouldDrain) {
            {
                std::unique_lock mlk(st_->mftMutex, std::chrono::milliseconds(150));
                if (mlk.owns_lock()) {
                    st_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
                    st_->mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                    sentEndOfStream = true;
                }
            }
            if (sentEndOfStream) {
                std::unique_lock lk(st_->stateMutex);
                st_->stateCv.wait_for(lk, std::chrono::milliseconds(150), [&] {
                    return st_->pendingOutputs == 0 || st_->drainComplete || st_->hasAsyncError;
                });
            }
        }
        {
            std::lock_guard lk(st_->stateMutex);
            st_->stopping.store(true, std::memory_order_release);
        }
        st_->stateCv.notify_all();
        {
            std::unique_lock lk(st_->stateMutex);
            st_->stateCv.wait_for(lk, std::chrono::milliseconds(150), [&] {
                return st_->activeInvokes == 0;
            });
        }
        {
            std::unique_lock mlk(st_->mftMutex, std::try_to_lock);
            if (mlk.owns_lock()) {
                st_->shutdownMftLocked(sentEndOfStream);
            }
        }
    }
    eventCallback_.Reset();
    codecApi_.Reset();
    st_.reset();
    pool_.clear();
    swInBuffer_.Reset();
    swInSample_.Reset();
    swInBufferSize_ = 0;
    uploadStaging_.Reset();
    staging_.Reset();
    if (context_) context_->Flush();
    context_.Reset();
    captureContext_.Reset();
    encodeDevice_.Reset();
}

bool Encoder::open(ID3D11Device* device, const std::string& backend, int w, int h, int fps, int bitrate,
                   ID3D11Device* encodeDevice, std::string* err, H264Profile h264Profile, bool hdr) {
    if (st_->mft || eventCallback_) { if (err) *err = "Encoder already open"; return false; }
    if (!ensureMediaFoundation(err)) return false;

    software_ = (backend == "h264_mf_software");
    vbrRateControl_ = false;
    nvencVbr_ = false;
    const bool hevc = backend.starts_with("hevc_");
    hdr_ = hdr && hevc && !software_;
    if (!encodeDevice) encodeDevice = device;
    encodeDevice_ = encodeDevice;
    if (encodeDevice_) encodeDevice_->GetImmediateContext(&context_);
    width_ = w;
    height_ = h;
    fps_ = std::max(1, fps);
    targetBitrate_ = std::max(1, bitrate);
    appliedBitrate_ = targetBitrate_;
    lastPts_ = 0;
    lastMfTime_ = 0;
    hasLastPts_ = false;
    swInBuffer_.Reset();
    swInSample_.Reset();
    swInBufferSize_ = 0;
    st_->stopping.store(false, std::memory_order_relaxed);
    st_->activeInvokes = 0;
    st_->inputCredits = 0;
    st_->pendingOutputs = 0;
    st_->drainComplete = false;
    st_->hasAsyncError = false;
    st_->timedOut = false;
    st_->mftShutDown = false;
    st_->asyncErrorMsg.clear();
    st_->shutdown.Reset();
    st_->dxgiManager.Reset();
    for (auto& e : st_->ptsRing) e.valid = false;
    st_->ptsWrite = 0;

    if ((software_ && device) || (device && device != encodeDevice)) {
        device->GetImmediateContext(&captureContext_);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = w;
        desc.Height = h;
        desc.Format = hdr_ ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (!setHrError(device->CreateTexture2D(&desc, nullptr, &staging_), "Create fallback readback surface", err))
            return false;
    }

    const GUID outSubtype = hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264;
    const GUID inSubtype = hdr_ ? MFVideoFormat_P010 : MFVideoFormat_NV12;
    MFT_REGISTER_TYPE_INFO inInfo{MFMediaType_Video, inSubtype};
    MFT_REGISTER_TYPE_INFO outInfo{MFMediaType_Video, outSubtype};

    IMFActivate** activates = nullptr;
    UINT32 count = 0;
    UINT vendorId = 0;
    if (software_) {
        MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                  MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                  nullptr, &outInfo, &activates, &count);
    } else {
        if (!encodeDevice) {
            if (err) *err = "No D3D11 device for hardware encoder";
            return false;
        }
        ComPtr<IMFAttributes> enumAttrs;
        if (!requireHr(MFCreateAttributes(&enumAttrs, 1), "Create MFT enum attributes", err)) return false;
        LUID luid{};
        if (!adapterInfo(encodeDevice, luid, vendorId, err)) return false;
        vbrRateControl_ = (vendorId == 0x8086);
        nvencVbr_ = (vendorId == 0x10DE);
        if (!requireHr(enumAttrs->SetBlob(MFT_ENUM_ADAPTER_LUID, reinterpret_cast<const UINT8*>(&luid), sizeof(luid)),
                       "Set adapter LUID", err))
            return false;
        if (!requireHr(MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER,
                                MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                                &inInfo, &outInfo, enumAttrs.Get(), &activates, &count),
                       "Enumerate hardware video encoder for adapter", err))
            return false;
        if (count == 0 && hdr_) {
            if (activates) { CoTaskMemFree(activates); activates = nullptr; }
            MFT_REGISTER_TYPE_INFO nv12In{MFMediaType_Video, MFVideoFormat_NV12};
            MFTEnum2(MFT_CATEGORY_VIDEO_ENCODER,
                     MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
                     &nv12In, &outInfo, enumAttrs.Get(), &activates, &count);
        }
    }

    HRESULT actHr = E_FAIL;
    for (UINT32 i = 0; i < count; ++i) {
        ComPtr<IMFTransform> candidate;
        actHr = activates[i]->ActivateObject(IID_PPV_ARGS(&candidate));
        if (SUCCEEDED(actHr) && candidate) {
            wchar_t* nameBuf = nullptr;
            UINT32 nameLen = 0;
            if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &nameBuf, &nameLen)) && nameBuf) {
                friendlyName_ = wideToUtf8(nameBuf);
                CoTaskMemFree(nameBuf);
            }
            st_->mft = std::move(candidate);
            break;
        }
    }
    for (UINT32 i = 0; i < count; ++i) activates[i]->Release();
    if (activates) CoTaskMemFree(activates);
    if (!st_->mft && software_ && !hevc) {
        static constexpr CLSID kMsH264EncoderMft = {
            0x6ca50344, 0x051a, 0x4ded, {0x97, 0x79, 0xa4, 0x33, 0x05, 0x16, 0x5e, 0x35}
        };
        actHr = CoCreateInstance(kMsH264EncoderMft, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&st_->mft));
        if (SUCCEEDED(actHr) && st_->mft) {
            friendlyName_ = "H264 Encoder MFT";
        }
    }
    if (!st_->mft) {
        if (count == 0 && FAILED(actHr)) {
            if (err) *err = "No Media Foundation encoder available for " + backend;
            return false;
        }
        return requireHr(actHr, "Activate video encoder MFT", err);
    }

    ComPtr<IMFAttributes> mftAttrs;
    if (SUCCEEDED(st_->mft->GetAttributes(&mftAttrs)) && mftAttrs) {
        UINT32 isAsync = 0;
        if (SUCCEEDED(mftAttrs->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync) {
            if (!requireHr(mftAttrs->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE), "Unlock async MFT", err)) return false;
            if (!requireHr(st_->mft.As(&st_->events), "Query IMFMediaEventGenerator", err)) return false;
            if (!requireHr(st_->mft.As(&st_->shutdown), "Query IMFShutdown", err)) return false;
            async_ = true;
        }
    }

    if (!software_) {
        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(encodeDevice_->QueryInterface(IID_PPV_ARGS(&mt)))) mt->SetMultithreadProtected(TRUE);
        UINT resetToken = 0;
        if (!requireHr(MFCreateDXGIDeviceManager(&resetToken, &st_->dxgiManager), "MFCreateDXGIDeviceManager", err)) return false;
        if (!requireHr(st_->dxgiManager->ResetDevice(encodeDevice_.Get(), resetToken), "ResetDevice on DXGI manager", err)) return false;
        if (!requireHr(st_->mft->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(st_->dxgiManager.Get())),
                       "Attach D3D11 device manager to MFT", err))
            return false;

        pool_.clear();
        pool_.reserve(4);
        for (int i = 0; i < 4; ++i) {
            ComPtr<ID3D11Texture2D> tex;
            if (!createPoolTexture(tex, err)) return false;
            ComPtr<PoolToken> token;
            token.Attach(new PoolToken());
            pool_.push_back({std::move(tex), std::move(token)});
        }
    }

    DWORD inCount = 0, outCount = 0;
    if (SUCCEEDED(st_->mft->GetStreamCount(&inCount, &outCount)) && inCount > 0 && outCount > 0) {
        std::vector<DWORD> inIds(inCount), outIds(outCount);
        if (SUCCEEDED(st_->mft->GetStreamIDs(inCount, inIds.data(), outCount, outIds.data()))) {
            inStreamId_ = inIds[0];
            st_->outStreamId = outIds[0];
        }
    }

    st_->mft.As(&codecApi_);
    const UINT32 rcMode = (vbrRateControl_ || nvencVbr_)
        ? eAVEncCommonRateControlMode_PeakConstrainedVBR
        : eAVEncCommonRateControlMode_CBR;
    setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonRateControlMode, rcMode);
    if (vbrRateControl_) {
        setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonMaxBitRate, 100000000u);
    } else if (nvencVbr_) {
        setCodecU32(codecApi_.Get(), CODECAPI_AVEncVideoMinQP, 20u);
        setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonBufferSize, static_cast<UINT32>(std::max(1, bitrate / 2)));
    } else {
        setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonBufferSize, static_cast<UINT32>(std::max(1, bitrate / 2)));
    }
    applyBitrate(targetBitrate_);
    setBool(codecApi_.Get(), CODECAPI_AVLowLatencyMode, true);
    setCodecU32(codecApi_.Get(), CODECAPI_AVEncMPVDefaultBPictureCount, 0);
    setCodecU32(codecApi_.Get(), CODECAPI_AVEncMPVGOPSize, static_cast<UINT32>(hevc ? std::min(7200, fps_ * 240) : fps_ * 4));
    setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonQualityVsSpeed, 50);

    ComPtr<IMFMediaType> outType;
    if (!requireHr(MFCreateMediaType(&outType), "Create output media type", err) ||
        !requireHr(outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Set output major type", err) ||
        !requireHr(outType->SetGUID(MF_MT_SUBTYPE, outSubtype), "Set output subtype", err) ||
        !requireHr(outType->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(bitrate)), "Set output bitrate", err) ||
        !requireHr(MFSetAttributeSize(outType.Get(), MF_MT_FRAME_SIZE, w, h), "Set output frame size", err) ||
        !requireHr(MFSetAttributeRatio(outType.Get(), MF_MT_FRAME_RATE, fps_, 1), "Set output frame rate", err) ||
        !requireHr(MFSetAttributeRatio(outType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1), "Set output PAR", err) ||
        !requireHr(outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), "Set output interlace", err))
        return false;
    outType->SetUINT32(MF_MT_YUV_MATRIX, hdr_ ? MFVideoTransferMatrix_BT2020_10 : MFVideoTransferMatrix_BT709);
    outType->SetUINT32(MF_MT_VIDEO_PRIMARIES, hdr_ ? MFVideoPrimaries_BT2020 : MFVideoPrimaries_BT709);
    outType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    UINT32 sdrTransfer = useBt709SdrTransfer(vendorId, friendlyName_)
        ? MFVideoTransFunc_709
        : MFVideoTransFunc_sRGB;
    auto applyOutputType = [&]() -> HRESULT {
        outType->SetUINT32(MF_MT_TRANSFER_FUNCTION, hdr_ ? MFVideoTransFunc_2084 : sdrTransfer);
        HRESULT res = E_FAIL;
        if (hevc) {
            outType->SetUINT32(MF_MT_MPEG2_PROFILE, hdr_ ? eAVEncH265VProfile_Main_420_10 : eAVEncH265VProfile_Main_420_8);
            res = st_->mft->SetOutputType(st_->outStreamId, outType.Get(), 0);
        } else {
            static constexpr UINT32 kProfiles[] = {
                eAVEncH264VProfile_High,
                eAVEncH264VProfile_Main,
                eAVEncH264VProfile_ConstrainedBase,
                eAVEncH264VProfile_Base
            };
            const size_t start = (h264Profile == H264Profile::High) ? 0
                               : (h264Profile == H264Profile::Main) ? 1 : 2;
            for (size_t i = start; i < sizeof(kProfiles) / sizeof(kProfiles[0]); ++i) {
                outType->SetUINT32(MF_MT_MPEG2_PROFILE, kProfiles[i]);
                res = st_->mft->SetOutputType(st_->outStreamId, outType.Get(), 0);
                if (SUCCEEDED(res)) break;
            }
        }
        if (FAILED(res) && !hdr_) {
            outType->DeleteItem(MF_MT_MPEG2_PROFILE);
            res = st_->mft->SetOutputType(st_->outStreamId, outType.Get(), 0);
        }
        return res;
    };
    HRESULT hr = applyOutputType();
    if (FAILED(hr) && !hdr_ && sdrTransfer == MFVideoTransFunc_sRGB) {
        sdrTransfer = MFVideoTransFunc_709;
        hr = applyOutputType();
    }
    if (FAILED(hr)) return requireHr(hr, ("SetOutputType [" + friendlyName_ + "]").c_str(), err);

    ComPtr<IMFMediaType> inType;
    if (!requireHr(MFCreateMediaType(&inType), "Create input media type", err) ||
        !requireHr(inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), "Set input major type", err) ||
        !requireHr(inType->SetGUID(MF_MT_SUBTYPE, inSubtype), "Set input subtype", err) ||
        !requireHr(MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, w, h), "Set input frame size", err) ||
        !requireHr(MFSetAttributeRatio(inType.Get(), MF_MT_FRAME_RATE, fps_, 1), "Set input frame rate", err) ||
        !requireHr(MFSetAttributeRatio(inType.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1), "Set input PAR", err) ||
        !requireHr(inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive), "Set input interlace", err))
        return false;
    inType->SetUINT32(MF_MT_YUV_MATRIX, hdr_ ? MFVideoTransferMatrix_BT2020_10 : MFVideoTransferMatrix_BT709);
    inType->SetUINT32(MF_MT_VIDEO_PRIMARIES, hdr_ ? MFVideoPrimaries_BT2020 : MFVideoPrimaries_BT709);
    inType->SetUINT32(MF_MT_TRANSFER_FUNCTION, hdr_ ? MFVideoTransFunc_2084 : sdrTransfer);
    inType->SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235);
    HRESULT inHr = st_->mft->SetInputType(inStreamId_, inType.Get(), 0);
    if (FAILED(inHr) && !hdr_ && sdrTransfer == MFVideoTransFunc_sRGB) {
        sdrTransfer = MFVideoTransFunc_709;
        if (SUCCEEDED(applyOutputType())) {
            inType->SetUINT32(MF_MT_TRANSFER_FUNCTION, sdrTransfer);
            inHr = st_->mft->SetInputType(inStreamId_, inType.Get(), 0);
        }
    }
    if (!requireHr(inHr, "SetInputType", err)) return false;

    setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonRateControlMode, rcMode);
    if (vbrRateControl_) {
        setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonMaxBitRate, 100000000u);
    } else if (nvencVbr_) {
        setCodecU32(codecApi_.Get(), CODECAPI_AVEncVideoMinQP, 20u);
        setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonBufferSize, static_cast<UINT32>(std::max(1, bitrate / 2)));
    }
    setBool(codecApi_.Get(), CODECAPI_AVLowLatencyMode, true);
    applyBitrate(targetBitrate_);

    MFT_OUTPUT_STREAM_INFO streamInfo{};
    if (!requireHr(st_->mft->GetOutputStreamInfo(st_->outStreamId, &streamInfo), "GetOutputStreamInfo", err)) return false;
    st_->providesSamples = (streamInfo.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
    st_->outBufferSize = std::max<DWORD>(streamInfo.cbSize, 1024 * 1024);

    if (!requireHr(st_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "Begin streaming", err)) return false;
    if (!requireHr(st_->mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "Start of stream", err)) return false;
    if (async_ && !startAsyncEvents(err)) return false;
    return true;
}

void Encoder::applyBitrate(int bitrate) {
    if (!codecApi_ || bitrate <= 0) return;
    appliedBitrate_ = bitrate;
    setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonMeanBitRate, static_cast<UINT32>(bitrate));
    if (!vbrRateControl_) {
        setCodecU32(codecApi_.Get(), CODECAPI_AVEncCommonMaxBitRate, static_cast<UINT32>(bitrate));
    }
}

void Encoder::setPacketCallback(Packet callback) {
    std::lock_guard lk(st_->callbackMutex);
    st_->packetCallback = std::move(callback);
}

void Encoder::setBitrate(int bitrate) {
    if (bitrate <= 0) return;
    std::lock_guard lk(st_->mftMutex);
    targetBitrate_ = bitrate;
    applyBitrate(bitrate);
}

} // namespace tv
