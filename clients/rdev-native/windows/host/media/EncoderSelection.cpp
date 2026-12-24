#include "Encoder.h"
#include "EncoderSelection.h"
#include "SmallContainers.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <tuple>
#include <d3d10.h>
#include <dxgi1_6.h>

namespace tv {
namespace {
using Clock = std::chrono::steady_clock;
struct Candidate { std::string name, label; ComPtr<ID3D11Device> device; };
struct Measured { Candidate candidate; EncoderMetrics metrics; };
using CacheKey = std::tuple<LONG, DWORD, int, int, int, VideoCodec, H264Profile, bool>;
std::mutex cacheMutex;
FlatMap<CacheKey, std::string> cache;

bool measure(Encoder& enc, ID3D11Texture2D* sample, const uint8_t* nv12, int fps, bool onCaptureGpu,
             EncoderMetrics& out, std::string* err) {
    constexpr int kProbeFrames = 16;
    std::mutex probeMutex;
    FlatMap<int64_t, Clock::time_point> submits;
    std::vector<double> latency;
    std::vector<double> bufferedFrames;
    int64_t lastSubmittedPts = 0;
    bool key = false;
    struct CallbackGuard {
        Encoder& enc;
        ~CallbackGuard() { enc.setPacketCallback({}); }
    } cbGuard{enc};
    enc.setPacketCallback([&](const EncodedPacket& p) {
        std::lock_guard lk(probeMutex);
        key |= p.key;
        if (auto it = submits.find(p.pts); it != submits.end() && p.pts > 0) {
            // Burst-submit probe frames to measure per-frame output latency.
            const double elapsed = std::chrono::duration<double, std::milli>(Clock::now() - it->second).count();
            const double lagMs = (std::max(lastSubmittedPts, p.pts) - p.pts) / 90.0;
            latency.push_back(std::max(elapsed, lagMs));
            bufferedFrames.push_back(lagMs * fps / 1000.0);
        }
    });
    const auto start = Clock::now();
    for (int i = 0; i < kProbeFrames; ++i) {
        int64_t pts = i * 90000 / fps;
        {
            std::lock_guard lk(probeMutex);
            submits.emplace(pts, Clock::now());
        }
        const bool ok = sample
            ? enc.encode(sample, pts, i == 0 || i == 8, err)
            : enc.encodeNv12(nv12, pts, i == 0 || i == 8, err);
        if (!ok) {
            return false;
        }
        std::lock_guard lk(probeMutex);
        lastSubmittedPts = pts;
    }
    if (!enc.drain(250, err)) {
        return false;
    }
    enc.setPacketCallback({});
    const double totalMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    if (!key || latency.size() < 6) {
        if (err) *err = "No usable low-delay stream";
        return false;
    }
    insertionSort(latency.begin(), latency.end());
    insertionSort(bufferedFrames.begin(), bufferedFrames.end());
    out.latencyP95Ms = latency[size_t(std::ceil(.95 * latency.size())) - 1];
    out.bufferedFramesP95 = bufferedFrames[size_t(std::ceil(.95 * bufferedFrames.size())) - 1];
    out.avgFrameMs = totalMs / kProbeFrames;
    out.onCaptureGpu = onCaptureGpu;
    return true;
}
} // namespace

std::unique_ptr<Encoder> selectEncoder(ID3D11Texture2D* sample, UINT vendor, VideoCodec codec, int fps, int bitrate,
                                      std::string& implementation, const std::vector<std::string>& failed,
                                      std::string* err, H264Profile h264Profile, bool hdr) {
    ComPtr<ID3D11Device> source;
    sample->GetDevice(&source);
    D3D11_TEXTURE2D_DESC desc{};
    sample->GetDesc(&desc);
    ComPtr<IDXGIDevice> dxgi;
    if (!setHrError(source.As(&dxgi), "Identify capture device", err)) return nullptr;
    ComPtr<IDXGIAdapter> adapter;
    if (!setHrError(dxgi->GetAdapter(&adapter), "Identify capture adapter", err)) return nullptr;
    DXGI_ADAPTER_DESC info{};
    if (!setHrError(adapter->GetDesc(&info), "Read capture adapter", err)) return nullptr;
    const bool useHdr = hdr && codec == VideoCodec::H265;
    CacheKey key{info.AdapterLuid.HighPart, info.AdapterLuid.LowPart, int(desc.Width), int(desc.Height), fps, codec, h264Profile, useHdr};
    std::string cached;
    { std::lock_guard lock(cacheMutex); if (auto i = cache.find(key); i != cache.end()) cached = i->second; }
    auto open = [&](const Candidate& choice, std::string* openErr) -> std::unique_ptr<Encoder> {
        auto enc = std::make_unique<Encoder>();
        if (!enc->open(source.Get(), choice.name, desc.Width, desc.Height, fps, bitrate, choice.device.Get(), openErr, h264Profile, useHdr))
            return nullptr;
        return enc;
    };
    std::vector<Measured> ranked;
    std::unique_ptr<Encoder> ready;
    auto tryCandidate = [&](Candidate c, bool onCaptureGpu) {
        if (std::find(failed.begin(), failed.end(), c.label) != failed.end()) return;
        std::string candErr;
        auto encoder = open(c, &candErr);
        if (!encoder) {
            std::fprintf(stderr, "%s: %s\n", c.label.c_str(), candErr.c_str());
            return;
        }
        if (c.label == cached) { implementation = c.label; ready = std::move(encoder); return; }
        EncoderMetrics metrics{};
        if (!measure(*encoder, sample, nullptr, fps, onCaptureGpu, metrics, &candErr)) {
            std::fprintf(stderr, "%s: %s\n", c.label.c_str(), candErr.c_str());
            return;
        }
        ranked.push_back({std::move(c), metrics});
    };
    for (auto& name : encoders(vendor, codec)) {
        tryCandidate({name, name, source}, true);
        if (ready) return ready;
    }
    std::vector<EncoderMetrics> captureMetrics;
    captureMetrics.reserve(ranked.size());
    for (const auto& m : ranked) captureMetrics.push_back(m.metrics);
    if (shouldProbeFallbackGpus(captureMetrics, fps)) {
        ComPtr<IDXGIFactory1> factory;
        if (!setHrError(adapter->GetParent(IID_PPV_ARGS(&factory)), "Enumerate fallback GPUs", err)) return nullptr;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> other;
            if (factory->EnumAdapters1(i, &other) != S_OK) break;
            DXGI_ADAPTER_DESC1 d{};
            other->GetDesc1(&d);
            if ((d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
                (d.AdapterLuid.LowPart == info.AdapterLuid.LowPart && d.AdapterLuid.HighPart == info.AdapterLuid.HighPart))
                continue;
            ComPtr<ID3D11Device> device;
            if (FAILED(D3D11CreateDevice(other.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)))
                continue;
            ComPtr<ID3D10Multithread> guard;
            if (SUCCEEDED(device.As(&guard))) guard->SetMultithreadProtected(TRUE);
            for (auto& name : encoders(d.VendorId, codec)) {
                tryCandidate({name, name + " (GPU " + std::to_string(i) + ")", device}, false);
                if (ready) return ready;
            }
        }
    }
    insertionSort(ranked.begin(), ranked.end(), [fps](const Measured& a, const Measured& b) {
        return encoderCandidateBetter(a.metrics, b.metrics, fps);
    });
    for (auto& m : ranked) {
        if (auto encoder = open(m.candidate, nullptr)) {
            implementation = m.candidate.label;
            std::lock_guard lock(cacheMutex);
            cache[key] = implementation;
            return encoder;
        }
    }
    if (codec == VideoCodec::H265) {
        if (err) *err = "No hardware HEVC encoder available";
        return nullptr;
    }
    Candidate software{"h264_mf_software", "h264_mf_software", source};
    if (std::find(failed.begin(), failed.end(), software.label) != failed.end()) {
        if (err) *err = "All encoders failed on this output";
        return nullptr;
    }
    auto encoder = open(software, err);
    if (!encoder) return nullptr;
    implementation = software.label;
    return encoder;
}

std::unique_ptr<Encoder> selectSoftwareEncoder(int width, int height, VideoCodec codec, int fps, int bitrate,
                                               std::string& implementation, const std::vector<std::string>& failed,
                                               std::string* err, H264Profile h264Profile) {
    if (codec == VideoCodec::H265) {
        if (err) *err = "No hardware HEVC encoder available";
        return nullptr;
    }
    static constexpr const char* kSoftwareLabel = "h264_mf_software";
    if (std::find(failed.begin(), failed.end(), kSoftwareLabel) != failed.end()) {
        if (err) *err = "All encoders failed on this output";
        return nullptr;
    }
    auto encoder = std::make_unique<Encoder>();
    if (!encoder->open(nullptr, kSoftwareLabel, width, height, fps, bitrate, nullptr, err, h264Profile)) {
        return nullptr;
    }
    implementation = kSoftwareLabel;
    return encoder;
}

std::unique_ptr<Encoder> selectNv12Encoder(int width, int height, VideoCodec codec, int fps, int bitrate,
                                           std::string& implementation, const std::vector<std::string>& failed,
                                           std::string* err, H264Profile h264Profile) {
    if (width < 2 || height < 2 || (width & 1) != 0 || (height & 1) != 0) {
        if (err) *err = "Invalid NV12 frame dimensions";
        return nullptr;
    }
    CacheKey key{0, 0, width, height, fps, codec, h264Profile, false};
    std::string cached;
    { std::lock_guard lock(cacheMutex); if (auto i = cache.find(key); i != cache.end()) cached = i->second; }

    auto open = [&](const Candidate& choice, std::string* openErr) -> std::unique_ptr<Encoder> {
        auto enc = std::make_unique<Encoder>();
        if (!enc->open(nullptr, choice.name, width, height, fps, bitrate, choice.device.Get(), openErr, h264Profile))
            return nullptr;
        return enc;
    };

    std::vector<Measured> ranked;
    std::vector<uint8_t> probeNv12;
    ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(i, &adapter) != S_OK) break;
            DXGI_ADAPTER_DESC1 d{};
            if (FAILED(adapter->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
            ComPtr<ID3D11Device> device;
            if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)))
                continue;
            ComPtr<ID3D10Multithread> guard;
            if (SUCCEEDED(device.As(&guard))) guard->SetMultithreadProtected(TRUE);
            for (auto& name : encoders(d.VendorId, codec)) {
                Candidate c{name, name + " (GPU " + std::to_string(i) + ")", device};
                if (std::find(failed.begin(), failed.end(), c.label) != failed.end()) continue;
                std::string candErr;
                auto encoder = open(c, &candErr);
                if (!encoder) {
                    std::fprintf(stderr, "%s: %s\n", c.label.c_str(), candErr.c_str());
                    continue;
                }
                if (c.label == cached) {
                    implementation = c.label;
                    return encoder;
                }
                if (probeNv12.empty()) {
                    probeNv12.assign(static_cast<size_t>(width) * static_cast<size_t>(height) * 3 / 2, 128);
                }
                EncoderMetrics metrics{};
                if (!measure(*encoder, nullptr, probeNv12.data(), fps, false, metrics, &candErr)) {
                    std::fprintf(stderr, "%s: %s\n", c.label.c_str(), candErr.c_str());
                    continue;
                }
                ranked.push_back({std::move(c), metrics});
            }
        }
    }

    insertionSort(ranked.begin(), ranked.end(), [fps](const Measured& a, const Measured& b) {
        return encoderCandidateBetter(a.metrics, b.metrics, fps);
    });
    for (auto& m : ranked) {
        if (auto encoder = open(m.candidate, nullptr)) {
            implementation = m.candidate.label;
            std::lock_guard lock(cacheMutex);
            cache[key] = implementation;
            return encoder;
        }
    }
    return selectSoftwareEncoder(width, height, codec, fps, bitrate, implementation, failed, err, h264Profile);
}

void invalidateEncoderCache(std::string_view implementation) {
    if (implementation.empty()) return;
    std::lock_guard lock(cacheMutex);
    for (auto it = cache.begin(); it != cache.end();) {
        if (it->second == implementation) {
            it = cache.erase(it);
        } else {
            ++it;
        }
    }
}

bool supportsHardwareHEVC() {
    static std::atomic_bool cachedTrue{false};
    if (cachedTrue.load(std::memory_order_acquire)) return true;
    static std::mutex probeMutex;
    std::lock_guard lock(probeMutex);
    if (cachedTrue.load(std::memory_order_acquire)) return true;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
    ComPtr<IDXGIFactory6> factory6;
    factory.As(&factory6);
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        HRESULT hr = factory6
            ? factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_MINIMUM_POWER, IID_PPV_ARGS(&adapter))
            : factory->EnumAdapters1(i, &adapter);
        if (hr != S_OK) break;
        DXGI_ADAPTER_DESC1 d{};
        if (FAILED(adapter->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        ComPtr<ID3D11Device> device;
        if (FAILED(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, nullptr)))
            continue;
        ComPtr<ID3D10Multithread> guard;
        if (SUCCEEDED(device.As(&guard))) guard->SetMultithreadProtected(TRUE);
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 1280; desc.Height = 720; desc.Format = DXGI_FORMAT_NV12;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        ComPtr<ID3D11Texture2D> sample;
        if (FAILED(device->CreateTexture2D(&desc, nullptr, &sample))) continue;
        std::string impl;
        if (selectEncoder(sample.Get(), d.VendorId, VideoCodec::H265, 60, 4000000, impl, {})) {
            cachedTrue.store(true, std::memory_order_release);
            return true;
        }
    }
    return false;
}
} // namespace tv
