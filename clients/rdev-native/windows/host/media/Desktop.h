#pragma once

#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tv {
struct DesktopSyncState;
class GraphicsCapture;
class WgcBridgeClient;
using Microsoft::WRL::ComPtr;

struct Display {
    std::string id;
    std::wstring name;
    RECT bounds;
    HWND window{};
    bool primary;
    UINT vendor;
    std::string gpu;
    bool hdr = false;
    int refreshRate = 60;
    UINT dpi = 96;
    HMONITOR monitor{};
    DXGI_MODE_ROTATION rotation = DXGI_MODE_ROTATION_IDENTITY;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput1> output;
};

std::vector<Display> displays(std::string* err = nullptr);
std::string formatHr(HRESULT result, const char* operation);
inline bool setHrError(HRESULT result, const char* operation, std::string* err) {
    if (SUCCEEDED(result)) return true;
    if (err) *err = formatHr(result, operation);
    return false;
}

enum class CaptureResult { Timeout, Frame, Recreate, DesktopSwitch, Error };

class Desktop {
public:
    static std::unique_ptr<Desktop> create(const Display& display, std::string* err = nullptr,
                                           int targetWidth = 0, int targetHeight = 0,
                                           bool hdrOutput = false);
    ~Desktop();
    // Acquires and converts on the same D3D11 device.
    CaptureResult captureFrame(unsigned timeout, bool showCursor = false, std::string* err = nullptr);
    bool capture(unsigned timeout, bool showCursor = false, std::string* err = nullptr) {
        return captureFrame(timeout, showCursor, err) == CaptureResult::Frame;
    }
    ID3D11Device* device() const { return device_.Get(); }
    ID3D11Texture2D* texture() const { return surface_.Get(); }
    const uint8_t* nv12Data() const { return softwareGdiFallback_ ? nv12Buffer_.data() : nullptr; }
    bool isSoftwareCapture() const { return softwareGdiFallback_; }
    uint32_t probedBridgePid() const { return probedBridgePid_; }
    void setSoftwareBridgeRecoveryPolicy(uint64_t probeDelayMs, uint32_t suppressedPid,
                                         uint64_t suppressedUntilMs = 0);
    int width() const { return width_; }
    int height() const { return height_; }
    bool cursorEmbedded() const { return cursorEmbedded_; }
    const char* cursorShape() const { return cursorShape_; }
    const char* captureMode() const;
    const char* colorConvertMode() const { return colorConvertMode_; }
    bool isHdrOutput() const { return hdrOutput_; }

private:
    Desktop() = default;
    static bool findOutputOnAnyHardwareAdapter(IDXGIFactory1* factory, const wchar_t* deviceName, LUID skipLuid,
                                              ComPtr<IDXGIAdapter1>& adapterOut, ComPtr<IDXGIOutput1>& outputOut);
    static float querySdrWhiteScale(const std::wstring& gdiDeviceName);
    static bool queryLiveOutputHdr(LUID adapterLuid, const std::wstring& deviceName,
                                   IDXGIOutput1* fallbackOutput, bool currentHdr);
    static bool isSecureDesktopActive();
    bool init(const Display& display, std::string* err, int targetWidth, int targetHeight, bool hdrOutput);
    bool openBridge(bool showCursor);
    ULONGLONG firstWgcFrameBy_{};
    ULONGLONG nextBridgeRetryAt_{};
    bool bridgeUnsupported_ = false;
    bool openDefaultCapture(bool showCursor);
    HRESULT duplicateOutput(const char** opOut = nullptr);
    bool ensureCompositedSurface(UINT width, UINT height);
    void drawCursorOnDc(HDC hdc, UINT width, UINT height);
    void resetCachedCaptureState();
    bool tryEnableSecureGdiFallback(bool allowed, const DesktopSyncState& sync,
                                    HRESULT fallbackHr, const char* fallbackOp, std::string* err);
    CaptureResult captureSecureGdi(unsigned timeout, bool showCursor, std::string* err);
    bool initSoftwareGdiFallback(std::string* err, bool recoverable);
    bool ensureSoftwareGdiSurface(UINT width, UINT height);
    void releaseSoftwareGdi();
    CaptureResult captureSoftwareGdi(unsigned timeout, bool showCursor, std::string* err);
    bool initNv12Shader();
    bool initVideoProcessorFallback(UINT srcWidth, UINT srcHeight, std::string* err);
    ID3D11ShaderResourceView* resolveSourceSrv(ID3D11Texture2D* texture, const D3D11_TEXTURE2D_DESC& srcDesc,
                                               std::string* err);
    bool convert(ID3D11Texture2D* texture, std::string* err);
    bool convertWithShader(ID3D11Texture2D* texture, std::string* err);
    ID3D11Texture2D* tonemapToBgra(ID3D11Texture2D* texture, const D3D11_TEXTURE2D_DESC& srcDesc);
    ID3D11Texture2D* compositeCursor(ID3D11Texture2D* texture);
    HMONITOR monitor_{};
    RECT bounds_{};
    std::wstring displayName_;
    LUID adapterLuid_{};
    bool monitorCapture_ = false;
    bool usingFallbackAdapter_ = false;
    bool gdiSecureFallback_ = false;
    bool softwareGdiFallback_ = false;
    bool softwareGdiRecoverable_ = false;
    uint32_t probedBridgePid_ = 0;
    uint32_t suppressedBridgePid_ = 0;
    uint64_t suppressedBridgeUntilMs_ = 0;
    uint64_t softwareBridgeProbeDelayMs_ = 2000;
    HDC memDc_{};
    HBITMAP dibSection_{};
    HGDIOBJ oldBitmap_{};
    void* dibBits_{};
    UINT dibWidth_ = 0;
    UINT dibHeight_ = 0;
    std::vector<uint8_t> nv12Buffer_;
    ULONGLONG secureDupDeadline_{};
    ULONGLONG fallbackDupDeadline_{};
    ULONGLONG nextGdiCaptureAt_{};
    bool hdr_ = false;
    bool hdrOutput_ = false;
    float sdrWhiteScale_ = 1.0f;
    ULONGLONG nextHdrCheckAt_{};
    std::unique_ptr<WgcBridgeClient> wgcBridge_;
    bool received_ = false;
    bool lastShowCursor_ = false;
    bool cursorEmbedded_ = false;
    const char* cursorShape_ = "default";
    const char* colorConvertMode_ = "unknown";
    std::unique_ptr<GraphicsCapture> graphics_;
    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<IDXGIOutput1> outputDevice_;
    ComPtr<IDXGIOutputDuplication> duplication_;
    ComPtr<ID3D11Texture2D> surface_;
    ComPtr<ID3D11RenderTargetView> yRtv_;
    ComPtr<ID3D11RenderTargetView> uvRtv_;
    ComPtr<ID3D11VertexShader> fullscreenVs_;
    ComPtr<ID3D11PixelShader> yPs_;
    ComPtr<ID3D11PixelShader> uvPs_;
    ComPtr<ID3D11PixelShader> tonemapPs_;
    ComPtr<ID3D11Buffer> colorParamsCb_;
    ComPtr<ID3D11SamplerState> linearSampler_;
    ComPtr<ID3D11RasterizerState> rasterizer_;
    ComPtr<ID3D11Texture2D> srvScratch_;
    ComPtr<ID3D11ShaderResourceView> srvScratchView_;
    ComPtr<ID3D11Texture2D> cachedSrcTex_;
    DXGI_FORMAT cachedSrcFormat_ = DXGI_FORMAT_UNKNOWN;
    ComPtr<ID3D11ShaderResourceView> cachedSrcSrv_;
    ComPtr<ID3D11VideoDevice> video_;
    ComPtr<ID3D11VideoContext> processorContext_;
    ComPtr<ID3D11VideoProcessorEnumerator> formats_;
    ComPtr<ID3D11VideoProcessor> processor_;
    ComPtr<ID3D11VideoProcessorOutputView> output_;
    ComPtr<ID3D11Texture2D> lastFrame_;
    ComPtr<ID3D11Texture2D> composited_;
    ComPtr<IDXGISurface1> compositedSurface_;
    ComPtr<ID3D11RenderTargetView> compositedRtv_;
    ComPtr<ID3D11ShaderResourceView> compositedSrv_;
    int width_, height_;
};
}
