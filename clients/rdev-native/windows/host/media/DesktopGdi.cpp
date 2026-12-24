#include "Desktop.h"
#include "CapturePolicy.h"
#include "DesktopSync.h"
#include "GraphicsCapture.h"
#include "WgcTrayBridge.h"
#include <algorithm>

namespace tv {
bool Desktop::ensureCompositedSurface(UINT width, UINT height) {
    if (width == 0 || height == 0) return false;
    if (composited_) {
        D3D11_TEXTURE2D_DESC cached{};
        composited_->GetDesc(&cached);
        if (cached.Width == width && cached.Height == height &&
            compositedSurface_ && compositedRtv_ && compositedSrv_) {
            return true;
        }
        composited_.Reset();
        compositedSurface_.Reset();
        compositedRtv_.Reset();
        compositedSrv_.Reset();
    }
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_GDI_COMPATIBLE;
    if (FAILED(device_->CreateTexture2D(&desc, nullptr, &composited_)) ||
        FAILED(composited_.As(&compositedSurface_)) ||
        FAILED(device_->CreateRenderTargetView(composited_.Get(), nullptr, &compositedRtv_)) ||
        FAILED(device_->CreateShaderResourceView(composited_.Get(), nullptr, &compositedSrv_))) {
        composited_.Reset();
        compositedSurface_.Reset();
        compositedRtv_.Reset();
        compositedSrv_.Reset();
        return false;
    }
    return true;
}

void Desktop::drawCursorOnDc(HDC hdc, UINT width, UINT height) {
    CURSORINFO ci{sizeof(ci)};
    if (!GetCursorInfo(&ci) || !(ci.flags & CURSOR_SHOWING) || !ci.hCursor) return;
    ICONINFO ii{};
    int hotX = 0, hotY = 0;
    if (GetIconInfo(ci.hCursor, &ii)) {
        hotX = static_cast<int>(ii.xHotspot);
        hotY = static_cast<int>(ii.yHotspot);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
    }
    const int x = ci.ptScreenPos.x - bounds_.left - hotX;
    const int y = ci.ptScreenPos.y - bounds_.top - hotY;
    if (x > -256 && y > -256 && x < static_cast<int>(width) && y < static_cast<int>(height)) {
        DrawIconEx(hdc, x, y, ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
    }
}

ID3D11Texture2D* Desktop::compositeCursor(ID3D11Texture2D* texture) {
    D3D11_TEXTURE2D_DESC srcDesc{};
    texture->GetDesc(&srcDesc);
    if (!tonemapToBgra(texture, srcDesc)) return texture;
    CURSORINFO ci{sizeof(ci)};
    if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && ci.hCursor) {
        HDC hdc = nullptr;
        if (SUCCEEDED(compositedSurface_->GetDC(FALSE, &hdc))) {
            drawCursorOnDc(hdc, srcDesc.Width, srcDesc.Height);
            compositedSurface_->ReleaseDC(nullptr);
        }
    }
    return composited_.Get();
}

bool Desktop::tryEnableSecureGdiFallback(bool allowed, const DesktopSyncState& sync,
                                         HRESULT fallbackHr, const char* fallbackOp, std::string* err) {
    const UINT w = static_cast<UINT>(bounds_.right - bounds_.left);
    const UINT h = static_cast<UINT>(bounds_.bottom - bounds_.top);
    if (allowed && ensureCompositedSurface(w, h)) {
        resetCachedCaptureState();
        hdrOutput_ = false;
        gdiSecureFallback_ = true;
        nextGdiCaptureAt_ = 0;
        return true;
    }
    if (!sync.attachedToInput && sync.lastError != ERROR_SUCCESS) {
        setHrError(HRESULT_FROM_WIN32(sync.lastError), "Switch to secure desktop", err);
    } else {
        setHrError(fallbackHr, fallbackOp, err);
    }
    return false;
}

CaptureResult Desktop::captureSecureGdi(unsigned timeout, bool showCursor, std::string* err) {
    const auto sync = checkThreadInputDesktop();
    if (sync.mismatch) {
        return CaptureResult::DesktopSwitch;
    }
    if (!sync.attachedToInput) {
        const DWORD winErr = sync.lastError != ERROR_SUCCESS ? sync.lastError : ERROR_ACCESS_DENIED;
        setHrError(HRESULT_FROM_WIN32(winErr), "Switch to secure desktop", err);
        return CaptureResult::Error;
    }
    if (!sync.isSecure) {
        return CaptureResult::Timeout;
    }
    const ULONGLONG now = GetTickCount64();
    if (showCursor == lastShowCursor_ && nextGdiCaptureAt_ != 0 && now < nextGdiCaptureAt_) {
        const ULONGLONG remaining = nextGdiCaptureAt_ - now;
        const DWORD waitMs = static_cast<DWORD>(std::min<ULONGLONG>(timeout, remaining));
        if (waitMs > 0) Sleep(waitMs);
        if (GetTickCount64() < nextGdiCaptureAt_) {
            return CaptureResult::Timeout;
        }
    }
    const UINT w = static_cast<UINT>(bounds_.right - bounds_.left);
    const UINT h = static_cast<UINT>(bounds_.bottom - bounds_.top);
    if (!ensureCompositedSurface(w, h)) {
        setHrError(E_FAIL, "Create secure desktop GDI surface", err);
        return CaptureResult::Error;
    }
    HDC dstDc = nullptr;
    const HRESULT getDcHr = compositedSurface_->GetDC(TRUE, &dstDc);
    if (FAILED(getDcHr) || !dstDc) {
        setHrError(FAILED(getDcHr) ? getDcHr : E_FAIL, "Acquire secure desktop GDI surface", err);
        return CaptureResult::Error;
    }
    HDC srcDc = ::GetDC(nullptr);
    if (!srcDc) {
        const DWORD winErr = GetLastError();
        compositedSurface_->ReleaseDC(nullptr);
        setHrError(HRESULT_FROM_WIN32(winErr ? winErr : ERROR_GEN_FAILURE), "Acquire secure desktop DC", err);
        return CaptureResult::Error;
    }
    const BOOL bltOk = BitBlt(dstDc, 0, 0, static_cast<int>(w), static_cast<int>(h),
                              srcDc, bounds_.left, bounds_.top, SRCCOPY);
    const DWORD bltErr = bltOk ? ERROR_SUCCESS : GetLastError();
    if (bltOk && showCursor) {
        drawCursorOnDc(dstDc, w, h);
    }
    ::ReleaseDC(nullptr, srcDc);
    const HRESULT relHr = compositedSurface_->ReleaseDC(nullptr);
    if (!bltOk) {
        setHrError(HRESULT_FROM_WIN32(bltErr ? bltErr : ERROR_GEN_FAILURE), "BitBlt secure desktop", err);
        return CaptureResult::Error;
    }
    if (FAILED(relHr)) {
        setHrError(relHr, "Release secure desktop GDI surface", err);
        return CaptureResult::Error;
    }
    cursorEmbedded_ = false;
    lastShowCursor_ = showCursor;
    if (!convert(composited_.Get(), err)) return CaptureResult::Error;
    received_ = true;
    nextGdiCaptureAt_ = GetTickCount64() + 33;
    return CaptureResult::Frame;
}

void Desktop::releaseSoftwareGdi() {
    if (memDc_ && oldBitmap_) {
        SelectObject(memDc_, oldBitmap_);
        oldBitmap_ = nullptr;
    }
    if (dibSection_) {
        DeleteObject(dibSection_);
        dibSection_ = nullptr;
    }
    if (memDc_) {
        DeleteDC(memDc_);
        memDc_ = nullptr;
    }
    dibBits_ = nullptr;
    dibWidth_ = 0;
    dibHeight_ = 0;
}

bool Desktop::ensureSoftwareGdiSurface(UINT width, UINT height) {
    if (width < 2 || height < 2) return false;
    if (memDc_ && dibSection_ && dibBits_ && dibWidth_ == width && dibHeight_ == height) {
        return true;
    }
    releaseSoftwareGdi();
    memDc_ = CreateCompatibleDC(nullptr);
    if (!memDc_) return false;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(width);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(height);
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    dibSection_ = CreateDIBSection(memDc_, &bmi, DIB_RGB_COLORS, &dibBits_, nullptr, 0);
    if (!dibSection_ || !dibBits_) {
        releaseSoftwareGdi();
        return false;
    }
    oldBitmap_ = SelectObject(memDc_, dibSection_);
    if (!oldBitmap_) {
        releaseSoftwareGdi();
        return false;
    }
    dibWidth_ = width;
    dibHeight_ = height;
    nv12Buffer_.resize(static_cast<size_t>(width_) * static_cast<size_t>(height_) * 3 / 2);
    return true;
}

void Desktop::setSoftwareBridgeRecoveryPolicy(uint64_t probeDelayMs, uint32_t suppressedPid,
                                              uint64_t suppressedUntilMs) {
    softwareBridgeProbeDelayMs_ = std::max<uint64_t>(kSoftwareBridgeProbeMs, probeDelayMs);
    suppressedBridgePid_ = suppressedPid;
    suppressedBridgeUntilMs_ = suppressedPid != 0u ? suppressedUntilMs : 0u;
    if (softwareGdiFallback_ && softwareGdiRecoverable_) {
        nextBridgeRetryAt_ = GetTickCount64() + softwareBridgeProbeDelayMs_;
    }
}

bool Desktop::initSoftwareGdiFallback(std::string* err, bool recoverable) {
    hdrOutput_ = false;
    wgcBridge_.reset();
    graphics_.reset();
    resetCachedCaptureState();
    outputDevice_.Reset();
    surface_.Reset();
    yRtv_.Reset();
    uvRtv_.Reset();
    fullscreenVs_.Reset();
    yPs_.Reset();
    uvPs_.Reset();
    tonemapPs_.Reset();
    colorParamsCb_.Reset();
    linearSampler_.Reset();
    rasterizer_.Reset();
    srvScratch_.Reset();
    srvScratchView_.Reset();
    cachedSrcSrv_.Reset();
    cachedSrcTex_.Reset();
    cachedSrcFormat_ = DXGI_FORMAT_UNKNOWN;
    output_.Reset();
    processor_.Reset();
    formats_.Reset();
    processorContext_.Reset();
    video_.Reset();
    compositedSrv_.Reset();
    compositedRtv_.Reset();
    compositedSurface_.Reset();
    composited_.Reset();
    context_.Reset();
    device_.Reset();

    const UINT w = static_cast<UINT>(std::max<LONG>(0, bounds_.right - bounds_.left));
    const UINT h = static_cast<UINT>(std::max<LONG>(0, bounds_.bottom - bounds_.top));
    if (!ensureSoftwareGdiSurface(w, h)) {
        setHrError(E_FAIL, "Create software GDI capture surface", err);
        return false;
    }
    hdr_ = false;
    gdiSecureFallback_ = false;
    softwareGdiFallback_ = true;
    softwareGdiRecoverable_ = recoverable;
    probedBridgePid_ = 0;
    fallbackDupDeadline_ = 0;
    colorConvertMode_ = "cpu_bt709";
    nextGdiCaptureAt_ = 0;
    nextBridgeRetryAt_ = recoverable ? (GetTickCount64() + softwareBridgeProbeDelayMs_) : 0;
    return true;
}

CaptureResult Desktop::captureSoftwareGdi(unsigned timeout, bool showCursor, std::string* err) {
    const auto sync = checkThreadInputDesktop();
    if (sync.mismatch) {
        return CaptureResult::DesktopSwitch;
    }
    if (monitor_) {
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(monitor_, &mi)) {
            if (mi.rcMonitor.left != bounds_.left || mi.rcMonitor.top != bounds_.top ||
                mi.rcMonitor.right != bounds_.right || mi.rcMonitor.bottom != bounds_.bottom) {
                return CaptureResult::Recreate;
            }
        }
    }
    const ULONGLONG now = GetTickCount64();
    if (shouldProbeSoftwareBridgeRecovery(monitorCapture_, softwareGdiRecoverable_, bridgeUnsupported_,
                                          sync.attachedToInput && !sync.isSecure, now, nextBridgeRetryAt_)) {
        const uint32_t pid = WgcBridgeClient::probeServerPid();
        if (pid != 0u && !isSoftwareBridgePidSuppressed(pid, suppressedBridgePid_, now, suppressedBridgeUntilMs_)) {
            probedBridgePid_ = pid;
            return CaptureResult::Recreate;
        }
        if (pid == 0u) {
            suppressedBridgePid_ = 0;
            suppressedBridgeUntilMs_ = 0;
            softwareBridgeProbeDelayMs_ = kSoftwareBridgeProbeMs;
        }
        nextBridgeRetryAt_ = now + softwareBridgeProbeDelayMs_;
    }
    if (showCursor == lastShowCursor_ && nextGdiCaptureAt_ != 0 && now < nextGdiCaptureAt_) {
        const ULONGLONG remaining = nextGdiCaptureAt_ - now;
        const DWORD waitMs = static_cast<DWORD>(std::min<ULONGLONG>(timeout, remaining));
        if (waitMs > 0) Sleep(waitMs);
        if (GetTickCount64() < nextGdiCaptureAt_) {
            return CaptureResult::Timeout;
        }
    }
    const UINT w = static_cast<UINT>(std::max<LONG>(0, bounds_.right - bounds_.left));
    const UINT h = static_cast<UINT>(std::max<LONG>(0, bounds_.bottom - bounds_.top));
    if (!ensureSoftwareGdiSurface(w, h)) {
        setHrError(E_FAIL, "Create software GDI capture surface", err);
        return CaptureResult::Error;
    }
    HDC srcDc = ::GetDC(nullptr);
    if (!srcDc) {
        const DWORD winErr = GetLastError();
        setHrError(HRESULT_FROM_WIN32(winErr ? winErr : ERROR_GEN_FAILURE), "Acquire desktop DC", err);
        return CaptureResult::Error;
    }
    const BOOL bltOk = BitBlt(memDc_, 0, 0, static_cast<int>(w), static_cast<int>(h),
                              srcDc, bounds_.left, bounds_.top, SRCCOPY);
    const DWORD bltErr = bltOk ? ERROR_SUCCESS : GetLastError();
    if (bltOk && showCursor) {
        drawCursorOnDc(memDc_, w, h);
    }
    ::ReleaseDC(nullptr, srcDc);
    if (!bltOk) {
        setHrError(HRESULT_FROM_WIN32(bltErr ? bltErr : ERROR_GEN_FAILURE), "BitBlt desktop", err);
        return CaptureResult::Error;
    }
    GdiFlush();
    bgraToNv12Bt709Scaled(static_cast<const uint8_t*>(dibBits_), static_cast<int>(w) * 4,
                          static_cast<int>(w), static_cast<int>(h),
                          width_, height_, nv12Buffer_.data());
    cursorEmbedded_ = false;
    lastShowCursor_ = showCursor;
    received_ = true;
    nextGdiCaptureAt_ = GetTickCount64() + 33;
    return CaptureResult::Frame;
}
} // namespace tv
