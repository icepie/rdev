#include "Desktop.h"
#include "CapturePolicy.h"
#include "DesktopSync.h"
#include "GraphicsCapture.h"
#include "WgcTrayBridge.h"
#include <d3d10.h>
#include <dxgi1_6.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <cstdio>
#include <iterator>
#include <utility>

namespace tv {
Desktop::~Desktop() {
    cachedSrcSrv_.Reset();
    cachedSrcTex_.Reset();
    cachedSrcFormat_ = DXGI_FORMAT_UNKNOWN;
    releaseSoftwareGdi();
}

std::string formatHr(HRESULT result, const char* operation) {
    char message[200];
    std::snprintf(message, sizeof(message), "%s (HRESULT 0x%08lx)", operation, static_cast<unsigned long>(result));
    return message;
}

namespace {
struct DisplayOwner {
    std::wstring deviceName;
    LUID adapterLuid{};
    bool hdr = false;
};

bool sameLuid(LUID a, LUID b) {
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

std::vector<DisplayOwner> queryDisplayOwners() {
    UINT32 pathCount = 0, modeCount = 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG status = ERROR_GEN_FAILURE;
    for (int attempt = 0; attempt < 3; ++attempt) {
        status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount);
        if (status != ERROR_SUCCESS || pathCount == 0) return {};
        paths.resize(pathCount);
        modes.resize(modeCount);
        status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
                                    &modeCount, modes.data(), nullptr);
        if (status == ERROR_SUCCESS) break;
        if (status != ERROR_INSUFFICIENT_BUFFER) return {};
    }
    if (status != ERROR_SUCCESS) return {};

    std::vector<DisplayOwner> owners;
    owners.reserve(pathCount);
    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
        sourceName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        sourceName.header.size = sizeof(sourceName);
        sourceName.header.adapterId = paths[i].sourceInfo.adapterId;
        sourceName.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS || !sourceName.viewGdiDeviceName[0])
            continue;
        bool seen = false;
        for (const auto& existing : owners) {
            if (_wcsicmp(existing.deviceName.c_str(), sourceName.viewGdiDeviceName) == 0) {
                seen = true;
                break;
            }
        }
        if (!seen) {
            DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO advColor{};
            advColor.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
            advColor.header.size = sizeof(advColor);
            advColor.header.adapterId = paths[i].targetInfo.adapterId;
            advColor.header.id = paths[i].targetInfo.id;
            const bool hdr = (DisplayConfigGetDeviceInfo(&advColor.header) == ERROR_SUCCESS) &&
                             (advColor.advancedColorEnabled != 0);
            owners.push_back({sourceName.viewGdiDeviceName, paths[i].sourceInfo.adapterId, hdr});
        }
    }
    return owners;
}

bool findHardwareAdapterByLuid(IDXGIFactory1* factory, LUID luid, ComPtr<IDXGIAdapter1>& out,
                               DXGI_ADAPTER_DESC1& descOut) {
    ComPtr<IDXGIFactory4> factory4;
    if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&factory4)))) {
        ComPtr<IDXGIAdapter1> candidate;
        if (SUCCEEDED(factory4->EnumAdapterByLuid(luid, IID_PPV_ARGS(&candidate))) && candidate) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(candidate->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
                out = std::move(candidate);
                descOut = desc;
                return true;
            }
        }
        return false;
    }
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> candidate;
        if (factory->EnumAdapters1(i, &candidate) != S_OK) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(candidate->GetDesc1(&desc)) &&
            sameLuid(desc.AdapterLuid, luid) &&
            (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
            out = std::move(candidate);
            descOut = desc;
            return true;
        }
    }
    return false;
}

bool findOutputOnAdapter(IDXGIAdapter1* adapter, const wchar_t* deviceName, ComPtr<IDXGIOutput1>& out) {
    for (UINT o = 0;; ++o) {
        ComPtr<IDXGIOutput> output;
        if (adapter->EnumOutputs(o, &output) != S_OK) break;
        DXGI_OUTPUT_DESC desc{};
        if (SUCCEEDED(output->GetDesc(&desc)) && desc.AttachedToDesktop &&
            _wcsicmp(desc.DeviceName, deviceName) == 0) {
            return SUCCEEDED(output.As(&out)) && out;
        }
    }
    return false;
}

bool outputMatchesAdapterLuid(IDXGIOutput1* output, LUID expected) {
    if (!output) return false;
    ComPtr<IDXGIAdapter1> parent;
    if (FAILED(output->GetParent(IID_PPV_ARGS(&parent))) || !parent) return false;
    DXGI_ADAPTER_DESC1 desc{};
    return SUCCEEDED(parent->GetDesc1(&desc)) && sameLuid(desc.AdapterLuid, expected);
}

bool isOutputHdr(IUnknown* output) {
    if (!output) return false;
    ComPtr<IDXGIOutput6> output6;
    if (FAILED(output->QueryInterface(IID_PPV_ARGS(&output6))) || !output6) return false;
    DXGI_OUTPUT_DESC1 desc1{};
    return SUCCEEDED(output6->GetDesc1(&desc1)) &&
           desc1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
}

} // namespace

std::vector<Display> displays(std::string* err) {
    ComPtr<IDXGIFactory1> factory;
    if (!setHrError(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1", err)) return {};
    ComPtr<IDXGIFactory6> factory6;
    factory.As(&factory6);
    const auto owners = queryDisplayOwners();
    std::vector<Display> result;
    for (UINT a = 0;; ++a) {
        ComPtr<IDXGIAdapter1> adapter;
        HRESULT hr = factory6
            ? factory6->EnumAdapterByGpuPreference(a, DXGI_GPU_PREFERENCE_MINIMUM_POWER, IID_PPV_ARGS(&adapter))
            : factory->EnumAdapters1(a, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (!setHrError(hr, "EnumAdapters1", err)) return {};
        DXGI_ADAPTER_DESC1 gpu{};
        if (!setHrError(adapter->GetDesc1(&gpu), "Adapter description", err)) return {};
        for (UINT o = 0;; ++o) {
            ComPtr<IDXGIOutput> output;
            hr = adapter->EnumOutputs(o, &output);
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            if (!setHrError(hr, "EnumOutputs", err)) return {};
            DXGI_OUTPUT_DESC desc{};
            if (!setHrError(output->GetDesc(&desc), "Output description", err)) return {};
            if (!desc.AttachedToDesktop) continue;
            bool duplicate = false;
            for (auto& existing : result) {
                if (_wcsicmp(existing.name.c_str(), desc.DeviceName) == 0) {
                    if (!existing.output && existing.adapter) {
                        DXGI_ADAPTER_DESC1 existingGpu{};
                        if (SUCCEEDED(existing.adapter->GetDesc1(&existingGpu)) &&
                            sameLuid(existingGpu.AdapterLuid, gpu.AdapterLuid)) {
                            if (SUCCEEDED(output.As(&existing.output)) && existing.output) {
                                existing.hdr = isOutputHdr(existing.output.Get());
                            }
                        }
                    }
                    duplicate = true;
                    break;
                }
            }
            if (duplicate) continue;

            // Resolve the owning adapter via QueryDisplayConfig sourceInfo.adapterId.
            ComPtr<IDXGIAdapter1> ownerAdapter = adapter;
            DXGI_ADAPTER_DESC1 ownerGpu = gpu;
            ComPtr<IDXGIOutput1> ownerOutput;
            if (!setHrError(output.As(&ownerOutput), "DXGI output", err)) return {};
            bool ownerHdr = false;
            for (const auto& owner : owners) {
                if (_wcsicmp(owner.deviceName.c_str(), desc.DeviceName) != 0) continue;
                ownerHdr = owner.hdr;
                if (!sameLuid(owner.adapterLuid, gpu.AdapterLuid)) {
                    ComPtr<IDXGIAdapter1> resolvedAdapter;
                    DXGI_ADAPTER_DESC1 resolvedGpu{};
                    if (findHardwareAdapterByLuid(factory.Get(), owner.adapterLuid, resolvedAdapter, resolvedGpu)) {
                        ownerAdapter = std::move(resolvedAdapter);
                        ownerGpu = resolvedGpu;
                        ownerOutput.Reset();
                        findOutputOnAdapter(ownerAdapter.Get(), desc.DeviceName, ownerOutput);
                    }
                }
                break;
            }

            MONITORINFO mi{sizeof(mi)};
            GetMonitorInfoW(desc.Monitor, &mi);
            Display item{};
            item.adapter = std::move(ownerAdapter);
            item.output = std::move(ownerOutput);
            item.monitor = desc.Monitor;
            item.rotation = desc.Rotation;
            UINT dpiX = 96, dpiY = 96;
            if (SUCCEEDED(GetDpiForMonitor(desc.Monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) && dpiX)
                item.dpi = dpiX;
            item.name = desc.DeviceName;
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (EnumDisplaySettingsW(desc.DeviceName, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
                item.refreshRate = static_cast<int>(mode.dmDisplayFrequency);
            item.id.reserve(item.name.size());
            for (wchar_t ch : item.name) item.id.push_back(static_cast<char>(ch));
            item.id = item.id.substr(item.id.find_last_of('\\') + 1);
            item.bounds = desc.DesktopCoordinates;
            item.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            item.vendor = ownerGpu.VendorId;
            if (ownerGpu.Description[0]) {
                int len = static_cast<int>(wcsnlen(ownerGpu.Description, 128));
                int bytes = WideCharToMultiByte(CP_UTF8, 0, ownerGpu.Description, len, nullptr, 0, nullptr, nullptr);
                if (bytes > 0) {
                    item.gpu.resize(bytes);
                    WideCharToMultiByte(CP_UTF8, 0, ownerGpu.Description, len, item.gpu.data(), bytes, nullptr, nullptr);
                }
            }
            item.hdr = ownerHdr || isOutputHdr(item.output ? static_cast<IUnknown*>(item.output.Get())
                                                           : static_cast<IUnknown*>(output.Get()));
            result.push_back(std::move(item));
        }
    }
    if (result.empty()) {
        EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT, LPARAM lp) -> BOOL {
            auto* out = reinterpret_cast<std::vector<Display>*>(lp);
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(mi);
            if (!GetMonitorInfoW(mon, &mi)) return TRUE;
            if (mi.rcMonitor.right <= mi.rcMonitor.left || mi.rcMonitor.bottom <= mi.rcMonitor.top) return TRUE;
            Display item{};
            item.monitor = mon;
            item.name = mi.szDevice;
            item.bounds = mi.rcMonitor;
            item.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            UINT dpiX = 96, dpiY = 96;
            if (SUCCEEDED(GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) && dpiX)
                item.dpi = dpiX;
            DEVMODEW mode{};
            mode.dmSize = sizeof(mode);
            if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
                item.refreshRate = static_cast<int>(mode.dmDisplayFrequency);
            item.id.reserve(item.name.size());
            for (wchar_t ch : item.name) item.id.push_back(static_cast<char>(ch));
            item.id = item.id.substr(item.id.find_last_of('\\') + 1);
            out->push_back(std::move(item));
            return TRUE;
        }, reinterpret_cast<LPARAM>(&result));
        for (auto& item : result) {
            for (const auto& owner : owners) {
                if (_wcsicmp(owner.deviceName.c_str(), item.name.c_str()) == 0) {
                    item.hdr = owner.hdr;
                    break;
                }
            }
        }
    }
    return result;
}

bool Desktop::findOutputOnAnyHardwareAdapter(IDXGIFactory1* factory, const wchar_t* deviceName, LUID skipLuid,
                                            ComPtr<IDXGIAdapter1>& adapterOut, ComPtr<IDXGIOutput1>& outputOut) {
    if (!factory || !deviceName || !deviceName[0]) return false;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> candidate;
        if (factory->EnumAdapters1(i, &candidate) != S_OK) break;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(candidate->GetDesc1(&desc)) ||
            (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 ||
            sameLuid(desc.AdapterLuid, skipLuid)) {
            continue;
        }
        ComPtr<IDXGIOutput1> output;
        if (findOutputOnAdapter(candidate.Get(), deviceName, output) && output) {
            adapterOut = std::move(candidate);
            outputOut = std::move(output);
            return true;
        }
    }
    return false;
}

float Desktop::querySdrWhiteScale(const std::wstring& gdiDeviceName) {
    if (gdiDeviceName.empty()) return 1.0f;
    UINT32 pathCount = 0, modeCount = 0;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    LONG status = ERROR_GEN_FAILURE;
    for (int attempt = 0; attempt < 3; ++attempt) {
        status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount);
        if (status != ERROR_SUCCESS || pathCount == 0) return 1.0f;
        paths.resize(pathCount);
        modes.resize(modeCount);
        status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(),
                                    &modeCount, modes.data(), nullptr);
        if (status == ERROR_SUCCESS) break;
        if (status != ERROR_INSUFFICIENT_BUFFER) return 1.0f;
    }
    if (status != ERROR_SUCCESS) return 1.0f;

    for (UINT32 i = 0; i < pathCount; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
        sourceName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        sourceName.header.size = sizeof(sourceName);
        sourceName.header.adapterId = paths[i].sourceInfo.adapterId;
        sourceName.header.id = paths[i].sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS ||
            _wcsicmp(sourceName.viewGdiDeviceName, gdiDeviceName.c_str()) != 0) {
            continue;
        }
        DISPLAYCONFIG_SDR_WHITE_LEVEL sdrWhite{};
        sdrWhite.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
        sdrWhite.header.size = sizeof(sdrWhite);
        sdrWhite.header.adapterId = paths[i].targetInfo.adapterId;
        sdrWhite.header.id = paths[i].targetInfo.id;
        if (DisplayConfigGetDeviceInfo(&sdrWhite.header) == ERROR_SUCCESS) {
            return std::max(1.0f, static_cast<float>(sdrWhite.SDRWhiteLevel) / 1000.0f);
        }
        return 1.0f;
    }
    return 1.0f;
}

bool Desktop::queryLiveOutputHdr(LUID adapterLuid, const std::wstring& deviceName,
                                 IDXGIOutput1* fallbackOutput, bool currentHdr) {
    if (!deviceName.empty()) {
        for (const auto& owner : queryDisplayOwners()) {
            if (_wcsicmp(owner.deviceName.c_str(), deviceName.c_str()) == 0) {
                return owner.hdr;
            }
        }
    }
    ComPtr<IDXGIFactory1> factory;
    if (!deviceName.empty() && SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory) {
        ComPtr<IDXGIAdapter1> adapter;
        DXGI_ADAPTER_DESC1 desc{};
        if (findHardwareAdapterByLuid(factory.Get(), adapterLuid, adapter, desc)) {
            ComPtr<IDXGIOutput1> output;
            if (findOutputOnAdapter(adapter.Get(), deviceName.c_str(), output) && output) {
                return isOutputHdr(output.Get());
            }
        }
        // Search all DXGI adapters for the matching GDI output name.
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> candidate;
            if (factory->EnumAdapters1(i, &candidate) == DXGI_ERROR_NOT_FOUND) break;
            if (!candidate) continue;
            ComPtr<IDXGIOutput1> output;
            if (findOutputOnAdapter(candidate.Get(), deviceName.c_str(), output) && output) {
                return isOutputHdr(output.Get());
            }
        }
    }
    if (fallbackOutput) return isOutputHdr(fallbackOutput);
    return currentHdr;
}

std::unique_ptr<Desktop> Desktop::create(const Display& display, std::string* err,
                                         int targetWidth, int targetHeight, bool hdrOutput) {
    std::unique_ptr<Desktop> d(new Desktop());
    if (!d->init(display, err, targetWidth, targetHeight, hdrOutput)) return nullptr;
    return d;
}

bool Desktop::init(const Display& display, std::string* err, int targetWidth, int targetHeight, bool hdrOutput) {
    bounds_ = display.bounds;
    displayName_ = display.name;
    monitorCapture_ = !display.window;
    monitor_ = display.monitor;
    if (!monitor_) {
        POINT center{(display.bounds.left + display.bounds.right) / 2,
                     (display.bounds.top + display.bounds.bottom) / 2};
        monitor_ = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);
    }
    const UINT w = static_cast<UINT>(std::max<LONG>(0, display.bounds.right - display.bounds.left));
    const UINT h = static_cast<UINT>(std::max<LONG>(0, display.bounds.bottom - display.bounds.top));
    const int nativeW = std::max(2, int(w) & ~1);
    const int nativeH = std::max(2, int(h) & ~1);
    width_ = targetWidth >= 2 ? std::max(2, targetWidth & ~1) : nativeW;
    height_ = targetHeight >= 2 ? std::max(2, targetHeight & ~1) : nativeH;

    ComPtr<IDXGIAdapter1> captureAdapter = display.adapter;
    DXGI_ADAPTER_DESC1 adapter{};
    bool isSoftwareAdapter = !captureAdapter;
    if (captureAdapter) {
        if (FAILED(captureAdapter->GetDesc1(&adapter))) {
            isSoftwareAdapter = true;
        } else {
            isSoftwareAdapter = (adapter.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
            adapterLuid_ = adapter.AdapterLuid;
        }
    }
    if (shouldUseSoftwareGdiFallback(!monitorCapture_, isSoftwareAdapter, false, false)) {
        return initSoftwareGdiFallback(err, false);
    }
    if (!captureAdapter) {
        return setHrError(E_INVALIDARG, "Get capture adapter LUID", err);
    }
    outputDevice_ = display.output;
    if (outputDevice_ && !outputMatchesAdapterLuid(outputDevice_.Get(), adapterLuid_)) {
        outputDevice_.Reset();
    }
    const bool secureAtInit = monitorCapture_ && isSecureDesktopActive();
    if (secureAtInit && !outputDevice_ && !displayName_.empty()) {
        ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) && factory) {
            ComPtr<IDXGIAdapter1> primaryAdapter;
            DXGI_ADAPTER_DESC1 primaryDesc{};
            if (findHardwareAdapterByLuid(factory.Get(), adapterLuid_, primaryAdapter, primaryDesc)) {
                findOutputOnAdapter(primaryAdapter.Get(), displayName_.c_str(), outputDevice_);
            }
            if (!outputDevice_) {
                ComPtr<IDXGIAdapter1> fallbackAdapter;
                ComPtr<IDXGIOutput1> fallbackOutput;
                if (findOutputOnAnyHardwareAdapter(factory.Get(), displayName_.c_str(), adapterLuid_,
                                                   fallbackAdapter, fallbackOutput)) {
                    DXGI_ADAPTER_DESC1 fallbackDesc{};
                    if (SUCCEEDED(fallbackAdapter->GetDesc1(&fallbackDesc))) {
                        captureAdapter = std::move(fallbackAdapter);
                        outputDevice_ = std::move(fallbackOutput);
                        adapterLuid_ = fallbackDesc.AdapterLuid;
                        usingFallbackAdapter_ = true;
                    }
                }
            }
        }
    }
    const HRESULT devHr = D3D11CreateDevice(captureAdapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device_, nullptr, &context_);
    if (FAILED(devHr)) {
        if (shouldUseSoftwareGdiFallback(!monitorCapture_, false, true, false)) {
            return initSoftwareGdiFallback(err, false);
        }
        return setHrError(devHr, "Create capture device", err);
    }
    ComPtr<ID3D10Multithread> protection;
    if (!setHrError(context_.As(&protection), "D3D multithread protection", err)) return false;
    protection->SetMultithreadProtected(TRUE);
    DXGI_MODE_ROTATION rotation = display.rotation;
    if (outputDevice_) {
        DXGI_OUTPUT_DESC desc{};
        if (!setHrError(outputDevice_->GetDesc(&desc), "Get display geometry", err)) return false;
        monitor_ = desc.Monitor;
        rotation = desc.Rotation;
    }
    hdr_ = display.hdr;
    if (monitorCapture_) {
        hdr_ = queryLiveOutputHdr(adapterLuid_, displayName_, outputDevice_.Get(), hdr_);
    }
    hdrOutput_ = hdrOutput && hdr_ && monitorCapture_;
    sdrWhiteScale_ = hdr_ ? querySdrWhiteScale(displayName_) : 1.0f;
    nextHdrCheckAt_ = GetTickCount64() + 1000;
    auto createSurface = [&](DXGI_FORMAT fmt) -> HRESULT {
        surface_.Reset();
        D3D11_TEXTURE2D_DESC target{};
        target.Width = width_;
        target.Height = height_;
        target.MipLevels = target.ArraySize = target.SampleDesc.Count = 1;
        target.Format = fmt;
        target.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        HRESULT hr = device_->CreateTexture2D(&target, nullptr, &surface_);
        if (FAILED(hr)) {
            target.BindFlags = D3D11_BIND_RENDER_TARGET;
            hr = device_->CreateTexture2D(&target, nullptr, &surface_);
        }
        return hr;
    };
    HRESULT texHr = createSurface(hdrOutput_ ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12);
    if (FAILED(texHr) && hdrOutput_) {
        hdrOutput_ = false;
        texHr = createSurface(DXGI_FORMAT_NV12);
    }
    if (FAILED(texHr)) {
        if (shouldUseSoftwareGdiFallback(!monitorCapture_, false, true, false)) {
            return initSoftwareGdiFallback(err, false);
        }
        return setHrError(texHr, "Create NV12 surface", err);
    }
    if (!initNv12Shader()) {
        if (hdrOutput_) {
            hdrOutput_ = false;
            texHr = createSurface(DXGI_FORMAT_NV12);
            if (FAILED(texHr)) {
                if (shouldUseSoftwareGdiFallback(!monitorCapture_, false, true, false)) {
                    return initSoftwareGdiFallback(err, false);
                }
                return setHrError(texHr, "Create NV12 surface", err);
            }
        }
        if (!initNv12Shader()) {
            std::string vpErr;
            if (!initVideoProcessorFallback(w, h, &vpErr)) {
                if (shouldUseSoftwareGdiFallback(!monitorCapture_, false, true, false)) {
                    return initSoftwareGdiFallback(err, false);
                }
                if (err) *err = std::move(vpErr);
                return false;
            }
        }
    }
    auto downgradeToSdr = [&]() -> bool {
        if (!hdrOutput_) return true;
        hdrOutput_ = false;
        if (FAILED(createSurface(DXGI_FORMAT_NV12))) return false;
        if (initNv12Shader()) return true;
        std::string vpErr;
        return initVideoProcessorFallback(w, h, &vpErr);
    };
    if (display.window) {
        graphics_ = GraphicsCapture::create(monitor_, device_.Get(), display.window, false, false, err, nullptr, hdr_);
        if (!graphics_) return false;
    } else if (isSecureDesktopActive()) {
        const auto sync = checkThreadInputDesktop();
        if (sync.mismatch) {
            setHrError(HRESULT_FROM_WIN32(ERROR_BUSY), "Switch to secure desktop", err);
            return false;
        }
        const char* dupOp = "Duplicate desktop output";
        HRESULT dupHr = duplicateOutput(&dupOp);
        if (FAILED(dupHr) && hdrOutput_ && downgradeToSdr()) {
            dupHr = duplicateOutput(&dupOp);
        }
        if (SUCCEEDED(dupHr)) {
            secureDupDeadline_ = startDeadlineOnce(0, GetTickCount64(), kSecureDesktopGraceMs);
        } else {
            const auto kind = classifyDuplicationError(dupHr);
            if (kind == DuplicationErrorKind::Transient) {
                secureDupDeadline_ = startDeadlineOnce(0, GetTickCount64(), kSecureDesktopGraceMs);
            } else if (!tryEnableSecureGdiFallback(
                           shouldActivateSecureGdiFallback(kind, true, sync.attachedToInput && sync.isSecure),
                           sync, dupHr, dupOp, err)) {
                return false;
            }
        }
    } else {
        if (checkThreadInputDesktop().mismatch) {
            setHrError(HRESULT_FROM_WIN32(ERROR_BUSY), "Switch to input desktop", err);
            return false;
        }
        if (!openDefaultCapture(false)) {
            bool dupOk = rotation == DXGI_MODE_ROTATION_IDENTITY && SUCCEEDED(duplicateOutput());
            if (!dupOk && rotation == DXGI_MODE_ROTATION_IDENTITY && hdrOutput_ && downgradeToSdr()) {
                dupOk = SUCCEEDED(duplicateOutput());
            }
            if (!dupOk) {
                std::string wgcErr;
                graphics_ = GraphicsCapture::create(monitor_, device_.Get(), nullptr, false, false, &wgcErr, nullptr, hdr_);
                if (!graphics_) {
                    if (shouldUseSoftwareGdiFallback(!monitorCapture_, false, false, true)) {
                        return initSoftwareGdiFallback(err, true);
                    }
                    if (err) *err = std::move(wgcErr);
                    return false;
                }
                firstWgcFrameBy_ = GetTickCount64() + 2000;
            }
        }
    }
    return true;
}

HRESULT Desktop::duplicateOutput(const char** opOut) {
    duplication_.Reset();
    if (outputDevice_ && !outputMatchesAdapterLuid(outputDevice_.Get(), adapterLuid_)) {
        outputDevice_.Reset();
    }
    auto refreshOutput = [&]() -> bool {
        if (displayName_.empty()) return false;
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || !factory) return false;
        ComPtr<IDXGIAdapter1> adapter;
        DXGI_ADAPTER_DESC1 desc{};
        if (!findHardwareAdapterByLuid(factory.Get(), adapterLuid_, adapter, desc)) return false;
        return findOutputOnAdapter(adapter.Get(), displayName_.c_str(), outputDevice_) && outputDevice_;
    };
    bool refreshed = false;
    if (!outputDevice_) {
        refreshed = true;
        if (!refreshOutput()) {
            if (opOut) *opOut = "Find DXGI output on capture adapter";
            return DXGI_ERROR_NOT_FOUND;
        }
    }
    auto tryDup = [&]() -> HRESULT {
        if (hdrOutput_) {
            ComPtr<IDXGIOutput5> output5;
            if (FAILED(outputDevice_.As(&output5)) || !output5) {
                return DXGI_ERROR_UNSUPPORTED;
            }
            static constexpr DXGI_FORMAT kHdrFormats[] = {
                DXGI_FORMAT_R16G16B16A16_FLOAT,
                DXGI_FORMAT_R10G10B10A2_UNORM,
            };
            const HRESULT hr1 = output5->DuplicateOutput1(
                device_.Get(), 0, static_cast<UINT>(std::size(kHdrFormats)), kHdrFormats, &duplication_);
            if (FAILED(hr1)) duplication_.Reset();
            return hr1;
        }
        if (shouldUseDuplicateOutput1(hdr_)) {
            ComPtr<IDXGIOutput5> output5;
            if (SUCCEEDED(outputDevice_.As(&output5)) && output5) {
                static constexpr DXGI_FORMAT kFormats[] = {
                    DXGI_FORMAT_R16G16B16A16_FLOAT,
                    DXGI_FORMAT_R10G10B10A2_UNORM,
                    DXGI_FORMAT_B8G8R8A8_UNORM,
                };
                const HRESULT hr1 = output5->DuplicateOutput1(
                    device_.Get(), 0, static_cast<UINT>(std::size(kFormats)), kFormats, &duplication_);
                if (SUCCEEDED(hr1) || classifyDuplicationError(hr1) == DuplicationErrorKind::DeviceLost) {
                    return hr1;
                }
                duplication_.Reset();
            }
        }
        return outputDevice_->DuplicateOutput(device_.Get(), &duplication_);
    };
    HRESULT hr = tryDup();
    if (FAILED(hr) && !refreshed && shouldRetryDuplicateOutputRefresh(hr)) {
        outputDevice_.Reset();
        if (refreshOutput()) {
            hr = tryDup();
        }
    }
    if (FAILED(hr) && opOut) *opOut = "Duplicate desktop output";
    return hr;
}
} // namespace tv
