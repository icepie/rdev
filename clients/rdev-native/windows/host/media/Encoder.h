#pragma once
#include "Desktop.h"
#include "EncoderSelection.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct IMFTransform;
struct IMFSample;
struct IMFMediaBuffer;
struct IMFMediaEventGenerator;
struct IMFAsyncCallback;
struct IMFAsyncResult;
struct IMFShutdown;
struct IMFDXGIDeviceManager;
struct ICodecAPI;

namespace tv {
enum class VideoCodec { H264, H265 };

struct EncodedPacket {
    const uint8_t* data = nullptr;
    size_t size = 0;
    int64_t pts = 0;
    bool key = false;
    double encodeSeconds = 0.0;
};

class Encoder {
public:
    Encoder();
    Encoder(const Encoder&) = delete;
    ~Encoder();

    bool open(ID3D11Device* device, const std::string& backend, int width, int height, int fps, int bitrate,
              ID3D11Device* encodeDevice = nullptr, std::string* err = nullptr,
              H264Profile h264Profile = H264Profile::Baseline, bool hdr = false);
    using Packet = std::function<void(const EncodedPacket&)>;
    void setPacketCallback(Packet callback);
    bool encode(ID3D11Texture2D* texture, int64_t pts, bool key,
                std::string* err = nullptr, bool isStaticSettle = false);
    bool encodeNv12(const uint8_t* nv12, int64_t pts, bool key,
                    std::string* err = nullptr, bool isStaticSettle = false);
    bool waitPending(unsigned timeoutMs, std::string* err = nullptr);
    bool drain(unsigned timeoutMs = 250, std::string* err = nullptr);
    void setBitrate(int bitrate);
    const std::string& friendlyName() const { return friendlyName_; }

private:
    friend struct EncoderTestAccess;
    struct AsyncEventCallback;
    struct PtsEntry {
        int64_t mfTime = 0;
        int64_t pts = 0;
        std::chrono::steady_clock::time_point submitTime{};
        bool valid = false;
    };
    struct AsyncState {
        ComPtr<IMFTransform> mft;
        ComPtr<IMFMediaEventGenerator> events;
        ComPtr<IMFShutdown> shutdown;
        ComPtr<IMFDXGIDeviceManager> dxgiManager;
        ComPtr<IMFSample> outSample;
        ComPtr<IMFMediaBuffer> outBuffer;
        DWORD outBufferCap = 0;
        DWORD outStreamId = 0;
        DWORD outBufferSize = 0;
        bool providesSamples = false;

        std::timed_mutex mftMutex;
        std::mutex stateMutex;
        std::condition_variable stateCv;
        std::mutex callbackMutex;
        Packet packetCallback;
        std::atomic_bool stopping{false};
        int activeInvokes = 0;
        int inputCredits = 0;
        int pendingOutputs = 0;
        bool drainComplete = false;
        bool hasAsyncError = false;
        bool timedOut = false;
        bool mftShutDown = false;
        std::string asyncErrorMsg;
        PtsEntry ptsRing[64]{};
        size_t ptsWrite = 0;

        ~AsyncState();
        void shutdownMftLocked(bool sentEndOfStream);
    };

    static bool requireHr(HRESULT hr, const char* op, std::string* err);
    static void setCodecU32(ICodecAPI* api, const GUID& prop, UINT32 val);
    static bool createDxgiSurfaceBuffer(ID3D11Texture2D* tex, ComPtr<IMFMediaBuffer>& buffer, std::string* err);
    static bool drainOutput(AsyncState& st, std::string* err, bool* producedOut = nullptr);
    static void recordAsyncError(AsyncState& st, HRESULT hr, const char* op);
    static void onAsyncEvent(const std::shared_ptr<AsyncState>& st, IMFAsyncCallback* self, IMFAsyncResult* result);
    bool startAsyncEvents(std::string* err);
    bool acquireSoftwareInput(DWORD nv12Size, ComPtr<IMFSample>& sample,
                              ComPtr<IMFMediaBuffer>& buffer, std::string* err);
    bool createPoolTexture(ComPtr<ID3D11Texture2D>& out, std::string* err);
    bool acquirePoolTexture(IMFSample* sample, ComPtr<ID3D11Texture2D>& out, std::string* err);
    bool uploadNv12ToTexture(ID3D11Texture2D* dstTex, const uint8_t* srcData, UINT srcRowPitch, std::string* err);
    bool submitSample(IMFSample* sample, int64_t pts, bool key,
                      std::string* err, bool isStaticSettle);
    void applyBitrate(int bitrate);

    std::shared_ptr<AsyncState> st_;
    ComPtr<IMFAsyncCallback> eventCallback_;
    ComPtr<ICodecAPI> codecApi_;
    ComPtr<ID3D11Device> encodeDevice_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11DeviceContext> captureContext_;
    ComPtr<ID3D11Texture2D> staging_;
    ComPtr<ID3D11Texture2D> uploadStaging_;
    ComPtr<IMFSample> swInSample_;
    ComPtr<IMFMediaBuffer> swInBuffer_;
    DWORD swInBufferSize_ = 0;
    struct PoolToken final : IUnknown {
        std::atomic<ULONG> refs{1};
        bool inUse() const { return refs.load(std::memory_order_acquire) > 1; }
        HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
            if (!ppv) return E_POINTER;
            if (riid == IID_IUnknown) {
                *ppv = static_cast<IUnknown*>(this);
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
    };
    struct PoolSlot {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<PoolToken> token;
    };
    std::vector<PoolSlot> pool_;
    size_t poolIndex_ = 0;
    std::string friendlyName_;
    DWORD inStreamId_ = 0;
    int width_ = 0;
    int height_ = 0;
    int fps_ = 60;
    unsigned inputTimeoutMs_ = 2000;
    int targetBitrate_ = 0;
    int appliedBitrate_ = 0;
    int64_t lastPts_ = 0;
    int64_t lastMfTime_ = 0;
    bool hasLastPts_ = false;
    bool async_ = false;
    bool software_ = false;
    bool hdr_ = false;
    bool vbrRateControl_ = false;
    bool nvencVbr_ = false;
};

std::vector<std::string> encoders(UINT vendor, VideoCodec codec = VideoCodec::H264);
std::unique_ptr<Encoder> selectEncoder(ID3D11Texture2D* sample, UINT vendor, VideoCodec codec, int fps, int bitrate,
                                      std::string& implementation, const std::vector<std::string>& failed,
                                      std::string* err = nullptr,
                                      H264Profile h264Profile = H264Profile::Baseline, bool hdr = false);
std::unique_ptr<Encoder> selectSoftwareEncoder(int width, int height, VideoCodec codec, int fps, int bitrate,
                                               std::string& implementation, const std::vector<std::string>& failed,
                                               std::string* err = nullptr,
                                               H264Profile h264Profile = H264Profile::Baseline);
std::unique_ptr<Encoder> selectNv12Encoder(int width, int height, VideoCodec codec, int fps, int bitrate,
                                           std::string& implementation, const std::vector<std::string>& failed,
                                           std::string* err = nullptr,
                                           H264Profile h264Profile = H264Profile::Baseline);
void invalidateEncoderCache(std::string_view implementation);
bool supportsHardwareHEVC();
} // namespace tv
